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
 *      sky (procedural with a KlySkyModel), volumetric fog (froxels lit by the sun through its cascades and
 *      by the clustered lights, integrated front to back on compute, then
 *      applied by depth), then transparent groups sorted back to front
 *      (each fogged by the froxels in front of it).
 *      KLY_RENDER_PATH_BASIC: one Lambert pass straight into the colour
 *      target (tools, tests, the editor's proxies).
 *   4. FULL only: TAA (jittered projection, reprojection from depth for
 *      static geometry), depth of field (half-resolution bokeh gather),
 *      motion blur (per-pixel motion: moving zones' motion vectors, camera motion
 *      from depth elsewhere), auto exposure
 *      (log-luminance histogram on compute, adapted over presentation
 *      time), bloom, tonemapping (ACES) with colour grading, chromatic
 *      aberration, film grain and sharpening, optional FXAA, into the renderer's colour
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

#include "celestial.h"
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
    /* World-shift geometry morphing: the shape of the paired mesh in the
     * other world, vertex for vertex (same count and order; NULL = none).
     * Drawn with KlyViewZone.morph, positions and normals blend towards it. */
    const KlyVec3 *morph_positions;
    const KlyVec3 *morph_normals;
    /* Second UV set and vertex colours (linear RGBA), both optional: shader
     * graphs read them (UV set 1, Vertex Color), the built-in shader
     * multiplies base colour by the vertex colour (glTF COLOR_0). Without
     * them a vertex has UV set 1 = its first set and white. */
    const KlyVec2 *uvs1;
    const KlyVec4 *colors;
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
    /* With ALPHA_MASK, under temporal AA (TAA, temporal upscaling): the
     * cutoff is dithered per pixel and frame (+-0.25 around alpha_cutoff),
     * so TAA averages masked edges into soft coverage (what alpha to
     * coverage does with MSAA, which the renderer doesn't use); without
     * temporal AA the plain alpha test. Not pipeline state. */
    KLY_RENDER_MATERIAL_ALPHA_DITHER = 1u << 4,
    /* Hair (the built-in shader): a stylized anisotropic highlight along
     * the strands, which run along the bitangent (+v), instead of the
     * round one, two lobes (a whitish one shifted to the root, a tinted
     * one to the tip), lit by the sun and the sky; double-sided hair
     * keeps its shading normal on back faces (cards shade as the volume
     * they are part of). Not pipeline state. */
    KLY_RENDER_MATERIAL_HAIR = 1u << 5,
    /* With ALPHA_MASK: cards (hair cards and locks) thin out seen edge on,
     * their cut-off rising as the card's own plane turns from the eye
     * (as the terrain's leaf cards do), so a card never reads as a plank
     * or a stick. The same test in the depth, shadow and lit passes. Not
     * pipeline state. */
    KLY_RENDER_MATERIAL_CARD_FADE = 1u << 6,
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
    /* Stylized skin shading (FULL path), both 0 = plain PBR. wrap (0..1)
     * lets diffuse light wrap past the terminator with a warm tint, a soft
     * subsurface look; toon (>= 2) quantises diffuse light into that many
     * soft bands. */
    float wrap;
    float toon;
    /* Shader-graph material (see "Shader-graph materials" below): a handle
     * from kly_renderer_material_shader_set, 0 = the built-in PBR shader.
     * `params` is the bindless index of its parameter block (a storage
     * buffer laid out by the compiled graph, kly/material.h), or
     * KLY_BINDLESS_NONE for the graph's defaults; it is only read when
     * `shader` is set. The factors above are the fallback the built-in
     * shader draws with while the material's shader is unavailable. */
    uint32_t shader;
    uint32_t params;
    /* A painted contour line (the built-in shader's FULL path; characters'
     * skin and clothes): where the surface turns away from the eye
     * (silhouettes and the folds that face away), about contour_width
     * pixels wide (heavier on the side away from the sun, fading far
     * away), in the base colour times contour_color (linear, 0..1: the
     * line is the surface's own colour deepened, and shades with it); 0 =
     * none. Under temporal AA it is averaged with
     * the rest of the image like any edge. */
    float contour_width;
    KlyVec3 contour_color;
    /* Tempera modelling (the built-in shader's FULL path, 0..1): the base
     * colour's hue turns cooler (towards green earth) in the half-tones
     * round the sun's terminator, warmer in the lights and deep shadows,
     * at the same chroma (perceptual, Oklab), with a matte sheen (the
     * roughness raised); 0 = plain. */
    float tempera;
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

/* 16 bytes. Per-vertex attributes beyond KlyGpuVertex (KlyMeshData.uvs1,
 * .colors), a parallel stream that only zones with such meshes have:
 * second UV set and the colour as unorm16x4 (r | g << 16, b | a << 16). */
typedef struct KlyGpuVertexAttr {
    float u1, v1;
    uint32_t color_rg, color_ba;
} KlyGpuVertexAttr;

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
    uint32_t flags;   /* KLY_GPU_INSTANCE_*; 0 when cooked */
} KlyGpuInstance;
/* Not drawn: culling drops its items and every vertex of it collapses
 * (static draws, shadows). Set with kly_renderer_zone_set_instance_hidden. */
#define KLY_GPU_INSTANCE_HIDDEN 1u

/* 32 bytes. Mesh LODs of one instanced mesh (mesh space): bounding sphere
 * and the simplification error of levels 1..levels-1 (level 0 is exact). */
#define KLY_MAX_MESH_LODS 4u
typedef struct KlyGpuLodGroup {
    float center[3], radius;
    float error[KLY_MAX_MESH_LODS - 1];
    uint32_t levels;
} KlyGpuLodGroup;
/* KlyZoneBatch.item_lods entries: (lod group << 2) | level, or this. */
#define KLY_ITEM_NO_LOD 0xffffffffu

/* 16 bytes. The morph target of one vertex (KlyMeshData.morph_positions),
 * in the space of the vertex; octahedral normal. */
typedef struct KlyGpuMorph {
    float px, py, pz;
    uint32_t normal;
} KlyGpuMorph;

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
    /* Keep an instance of its own even when its mesh is used once (the mesh
     * is instanced rather than merged), so it can be hidden on its own. */
    bool own_instance;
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
    /* Mesh LODs: instanced meshes of at least lod_min_triangles (0 = 256)
     * get up to lod_levels - 1 simplified levels (meshoptimizer, about half
     * the triangles each, submesh borders kept so submeshes stay sealed).
     * Merged (single-use) geometry gets the same per merged source (one
     * submesh of one instance, simplified from its pre-transformed zone
     * space vertices, with a LOD group of its own), so a large unique
     * mesh coarsens with distance like a kit piece; morphing zones (world
     * shifts) keep their merged geometry at level 0. Every level is
     * clusters and items of its own; culling draws, per instance (merged:
     * per source), the coarsest level whose error projects within a pixel
     * (KlyCullView.lod_scale, render.mesh_lod_bias). Static (unculled)
     * draws are level 0. 0 or 1 = no LODs. */
    uint32_t lod_levels;
    uint32_t lod_min_triangles;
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
    const uint32_t *item_lods;      /* per item (KLY_ITEM_NO_LOD: always drawn), NULL without LODs */
    const KlyGpuMorph *morph;       /* per vertex, NULL when no mesh morphs (vertices without a target: themselves) */
    const KlyGpuVertexAttr *attrs;  /* per vertex, NULL when no mesh has a second UV set or colours */
    const KlyGpuLodGroup *lod_groups;
    uint32_t lod_group_count;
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

/* One merged, simplified mesh: one submesh per source material with the
 * source UVs, until kly_hlod_bake_atlas gives it one atlas material (and
 * tangents along the atlas charts). */
typedef struct KlyHlodMesh {
    KlyVec3 *positions;
    KlyVec3 *normals;
    KlyVec2 *uvs;
    KlyVec4 *tangents; /* NULL unless an atlas was baked */
    /* second UV set and vertex colours, when a source had them (NULL =
     * none: set 1 = set 0, white); an atlas bake consumes them */
    KlyVec2 *uvs1;
    KlyVec4 *colors;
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
/* Simplifies a triangle list towards `target` indices (meshoptimizer):
 * keeping the borders of open surfaces, or with `sloppy` merging freely
 * (many small disjoint parts, like leaves). Writes up to index_count
 * indices into out; returns how many (0 = failed). Deterministic. */
uint32_t kly_mesh_simplify(const KlyVec3 *positions, uint32_t vertex_count, const uint32_t *indices, uint32_t index_count,
                           uint32_t target, bool sloppy, uint32_t *out);
/* ---- HLOD material atlases ------------------------------------------------------
 * kly_hlod_bake_atlas re-parameterises an HLOD mesh into one atlas (charts
 * by dominant axis and connectivity, projected flat, shelf-packed at the
 * largest texel density that fits) and bakes its source materials into it
 * on the CPU: base colour (alpha of masked materials), tangent-space
 * normal (the source normal maps moved into the charts' frames), ORM
 * (R occlusion, G roughness, B metallic: factors times textures) and
 * emission (factor times texture, linear, stored divided by
 * emissive_scale, the largest emitted value, so HDR emission survives
 * RGBA8). The mesh is replaced: submesh 0 uses material 0 (the opaque or
 * masked atlas); triangles of alpha-blended materials are baked into the
 * same atlas in charts of their own (base alpha = their opacity) and
 * become submesh 1 with material 1 (the atlas drawn alpha-blended).
 * Deterministic. False (mesh untouched) when nothing can be baked or the
 * charts don't fit. */

typedef struct KlyAtlasImage {
    uint32_t width, height; /* 0 = none */
    const uint8_t *rgba;    /* RGBA8, sampled bilinear with repeat */
    uint32_t uv_set;        /* the mesh UV set it maps with (glTF texCoord: 0 or 1) */
} KlyAtlasImage;

/* Base colour is multiplied by the vertex colour (glTF COLOR_0, like the
 * built-in shader). A `gpu` material (a shader-graph material) is baked
 * from its factors on the CPU and its triangles are recorded in
 * KlyHlodAtlas.gpu, so kly_hlod_atlas_bake_gpu can bake its shader over
 * them on the main thread. */
typedef struct KlyHlodAtlasMaterial {
    KlyMaterialDesc desc; /* factors and flags (its texture indices are ignored) */
    KlyAtlasImage base, normal, metal_rough, occlusion, emissive;
    bool gpu;
} KlyHlodAtlasMaterial;

/* 96 bytes: a vertex of the GPU bake (the material contract's vs_bake):
 * atlas position (0..1), the source's position, normal, the chart's
 * tangent (w = 1), UV sets 0 and 1 and colour, then its barycentric
 * weights in its source triangle and that triangle's first vertex (the
 * three exact corners, consecutive). fs_bake interpolates the source
 * corners' attributes with the weights clamped to 0..1 and renormalised,
 * as the CPU bake does, so a grown slack copy's texels take the clamped
 * values, not ones extrapolated past the triangle. */
typedef struct KlyAtlasBakeVertex {
    float atlas[2];
    float pos[3], normal[3];
    float tangent[4];
    float uv[2], uv1[2];
    float color[4];
    float bary[3];
    uint32_t tri;
} KlyAtlasBakeVertex;

/* What a GPU bake draws: the triangles of `gpu` materials, by material
 * (KlySubmesh.material = the source material index), and which texels the
 * CPU bake covered (bit 0) and which belong to `gpu` triangles (bit 1).
 * After the range_count ranges come slack_range_count more: each triangle
 * grown by the CPU bake's conservative slack (corners at barycentric
 * weights (1 + 2s, -s, -s) of the source triangle, whose attributes are
 * read clamped to its edges), drawn first so thin triangles still cover
 * the texels the CPU marked. */
typedef struct KlyHlodAtlasGpuBake {
    KlyAtlasBakeVertex *vertices;
    uint32_t vertex_count;
    uint32_t *indices;
    uint32_t index_count;
    KlySubmesh *ranges;
    uint32_t range_count;
    uint32_t slack_range_count;
    uint8_t *texels; /* size * size */
} KlyHlodAtlasGpuBake;

typedef struct KlyHlodAtlas {
    uint32_t size, mip_count;
    uint8_t *base, *normal, *orm; /* RGBA8, mips concatenated, largest first */
    uint8_t *emissive;            /* RGBA8 (linear, times emissive_scale), NULL when nothing emits */
    float emissive_scale;
    uint64_t mip_offset[16];
    bool alpha_mask;              /* a source was alpha-masked: base alpha is coverage */
    float alpha_cutoff;
    uint32_t kept;                /* source submeshes kept as they were (0: alpha-blended ones are baked too) */
    uint32_t blended;             /* triangles in the alpha-blended submesh (1) */
    float density;                /* texels per metre */
    KlyHlodAtlasGpuBake *gpu;     /* triangles of `gpu` materials (NULL = none, or baked) */
    bool gpu_baked;               /* kly_hlod_atlas_bake_gpu replaced their texels */
} KlyHlodAtlas;

bool kly_hlod_bake_atlas(KlyHlodMesh *mesh, const KlyHlodAtlasMaterial *mats, uint32_t mat_count, uint32_t size,
                         KlyHlodAtlas *out);
void kly_hlod_atlas_free(KlyHlodAtlas *a);
/* Drops the GPU bake record, keeping the CPU bake's fallback factors as
 * final (a bake whose shaders can't run). */
void kly_hlod_atlas_free_gpu_record(KlyHlodAtlas *a);
/* A deep copy (the GPU bake record included). */
void kly_hlod_atlas_copy(KlyHlodAtlas *dst, const KlyHlodAtlas *src);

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
    /* Mesh LOD selection: level l is drawn while error[l] * instance scale *
     * lod_scale <= distance (camera to the group's sphere); lod_scale =
     * proj[1][1] * height / 2 / threshold_px * 2^-bias
     * (kly_render_lod_scale). 0 = level 0 only. */
    float lod_scale;
} KlyCullView;

/* lod_scale for a projection, viewport height and render.mesh_lod_bias
 * (one pixel of error at bias 0). */
float kly_render_lod_scale(KlyMat4 proj, uint32_t height, float bias);
/* The mesh LOD level culling picks for an item's instance (CPU reference). */
uint32_t kly_render_lod_select(const KlyZoneBatch *b, const KlyCullView *v, uint32_t item);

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

/* HLOD atlases (see "HLOD material atlases" above). */
/* GPU bake (main thread, blocking): draws the recorded triangles of `gpu`
 * materials with their shaders (materials[i] for source material i: its
 * shader and parameter block; KlyMaterialDesc.shader 0 = keep the CPU
 * bake) into float targets through the material contract's vs_bake /
 * fs_bake (the material's surface at the source's position, normal, UVs
 * and colour: base, normal in the chart's frame, ORM, emission), reads
 * them back and replaces those texels; then dilates and rebuilds the mips
 * like the CPU bake. Frees the record. False (atlas unchanged) without
 * anything to bake or a shader. `textures` are the keys of the textures
 * the materials' parameter blocks use (kly_renderer_texture_acquire): with
 * texture streaming they are read whole for the bake, whatever is resident
 * (so a bake never samples a texture's fallback or a low mip). */
bool kly_hlod_atlas_bake_gpu(KlyRenderer *r, KlyHlodAtlas *a, const KlyMaterialDesc *materials, uint32_t count,
                             const uint64_t *textures, uint32_t texture_count);

typedef struct KlySettings KlySettings;

typedef struct KlyRendererDesc {
    KlyFormat color_format; /* every view's output; 0 = RGBA8_UNORM */
    KlyFormat depth_format; /* 0 = D32_FLOAT */
    /* Texture streaming (see "Textures"): uploads on the transfer queue,
     * mips by screen-space need within a budget. Off: blocking uploads of
     * whole mip chains (tools, tests). */
    bool texture_streaming;
    uint64_t texture_budget; /* streaming: bytes of resident texture memory; 0 = 512 MiB */
    uint64_t upload_budget;  /* streaming: bytes started per frame; 0 = 8 MiB */
    /* streaming: loader threads reading (and decoding) mips, 1..8; 0 = half
     * the CPUs, 1..4. Each load fills its own staging buffer, so results
     * don't depend on the count or on which thread ran a load. */
    uint32_t texture_loaders;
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
    bool auto_exposure;       /* render.post.auto_exposure: views get KLY_VIEW_AUTO_EXPOSURE (see kly_render_view_flags) */
    float render_scale;       /* display.render_scale: 3D resolution / output (kly_render_internal_size) */
    uint32_t upscaler;        /* render.aa.upscaler: KLY_UPSCALER_* (kly_render_add_upscale) */
    float mesh_lod_bias;      /* render.mesh_lod_bias: log2 scale of the mesh LOD error threshold (> 0 coarser) */
    uint32_t grading;         /* render.post.grading: KLY_GRADING_* (views with a KlyRenderGrade) */
} KlyRenderSettings;

enum { KLY_GRADING_OFF, KLY_GRADING_BASIC /* no LUT */, KLY_GRADING_FULL };

enum { KLY_AO_OFF, KLY_AO_SSAO, KLY_AO_GTAO };
/* render.aa.upscaler options, all the engine's own code (vendor SDKs such
 * as DLSS or XeSS can't ship in this GPL engine; a game can supply one as a
 * plugin):
 *   FSR       edge-adaptive spatial upscaling with contrast-adaptive
 *             sharpening (FSR 1 style), after post-processing;
 *   TEMPORAL  FSR 2 style temporal upscaling: jittered internal frames
 *             accumulated into a full-resolution history (reprojected by
 *             motion vectors and depth, clipped to the current
 *             neighbourhood), replacing TAA, then sharpened;
 *   PLUGIN    the upscaler a game registered with
 *             kly_renderer_set_upscaler_plugin, TEMPORAL without one. */
enum { KLY_UPSCALER_OFF, KLY_UPSCALER_FSR, KLY_UPSCALER_TEMPORAL, KLY_UPSCALER_PLUGIN };

/* The defaults of the settings table (the High preset). */
void kly_render_settings_default(KlyRenderSettings *out);
/* Applied values from the registry (missing keys keep their defaults). */
void kly_render_settings_from(const KlySettings *s, KlyRenderSettings *out);
/* Returns true when pipelines or samplers were rebuilt. */
bool kly_renderer_set_settings(KlyRenderer *r, const KlyRenderSettings *s);
const KlyRenderSettings *kly_renderer_settings(const KlyRenderer *r);
/* The 3D resolution for an output size at the applied render scale (at
 * least 1x1, at most 2x the output). */
void kly_render_internal_size(const KlyRenderer *r, uint32_t out_w, uint32_t out_h, uint32_t *w, uint32_t *h);
/* View flags the settings switch on for a game's main view (auto exposure). */
uint32_t kly_render_view_flags(const KlyRenderer *r);
/* Scales `src` (the renderer's colour format, display values) to width x
 * height with the applied upscaler: FSR = edge-adaptive upsampling (EASU)
 * then robust contrast-adaptive sharpening (RCAS, strength from
 * render.aa.sharpening); otherwise bilinear. Returns src when the sizes
 * already match. Draw the UI after this so it stays sharp. */
KlyRgTexture kly_render_add_upscale(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture src, uint32_t width, uint32_t height);

/* A view's upscaling with the applied upscaler (what games call): src is
 * the view's final image (after portals and shift composites) at the
 * internal size, vo the view's outputs (depth, motion vectors, constants,
 * jitter) and history the view's (TEMPORAL keeps its full-resolution
 * accumulation there). TEMPORAL and PLUGIN need the view to have been
 * added with that history (the renderer then jitters it and skips TAA);
 * without one they upscale like FSR. Returns src when the sizes match.
 * A linear view (vo->linear: temporal upscaling) hands over its exposed
 * linear HDR image: TEMPORAL accumulates it at the output size before
 * bloom and tonemapping, which follow here (FSR, PLUGIN and matching sizes
 * finish it first); vo->velocity may be the composites' motion
 * (kly_portal_render, kly_render_add_shift_velocity) rather than the
 * view's own. */
typedef struct KlyViewOutputs KlyViewOutputs;
/* A KLY_VIEW_METER_LATER view's auto exposure, metered on `exposed`: its
 * colour with what was composited into it (still exposed linear HDR, the
 * view's size). The adapted exposure applies from the next frame. Nothing
 * for other views. */
void kly_render_add_view_metering(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture exposed, const KlyViewOutputs *vo);
KlyRgTexture kly_render_add_view_upscale(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture src, const KlyViewOutputs *vo,
                                         KlyViewHistory *history, uint32_t width, uint32_t height);
/* Whether views with a history are rendered for temporal upscaling now
 * (render.aa.upscaler TEMPORAL or PLUGIN with render.render_scale < 1). */
bool kly_render_temporal_upscaling(const KlyRenderer *r);

/* ---- Upscaler plugins ---------------------------------------------------------------
 * A game (or a module) can supply its own upscaler, for example one built
 * on a vendor SDK it ships itself under that SDK's terms, as
 * render.aa.upscaler = plugin. Each frame the renderer calls `upscale`
 * while building the graph, with the view's jittered colour (display
 * values), depth, motion vectors and constants; the plugin adds passes
 * (kly_rg_* with its own pipelines, or raw RHI work in pass callbacks)
 * and returns a texture of the output size in the colour's format. A
 * plugin that returns 0 falls back to the built-in TEMPORAL path for that
 * frame. Jitter follows kly_render_jitter (Halton 2, 3); `reset` is set
 * after a history reset (camera cut). Registering NULL removes it; the
 * plugin's user data must outlive the renderer or the registration. */
typedef struct KlyUpscalerInputs {
    KlyRgTexture color;          /* internal size, the renderer's colour format */
    KlyRgTexture depth;          /* internal size, D32 (0 near .. 1 far) */
    KlyRgTexture velocity;       /* RG16F NDC previous - current (0 = no moving zones); unwritten = camera motion */
    KlyRgBuffer view_constants;  /* shaders/render_common.slang VIEW_* */
    uint32_t in_width, in_height, out_width, out_height;
    KlyVec2 jitter_px;           /* this frame's sub-pixel jitter, internal pixels */
    KlyMat4 view, proj;          /* unjittered */
    bool reset;
    float sharpness;             /* render.aa.sharpening, 0..1 */
} KlyUpscalerInputs;

typedef struct KlyUpscalerPlugin {
    const char *name;
    KlyRgTexture (*upscale)(void *user, KlyRenderGraph *g, KlyRenderer *r, const KlyUpscalerInputs *in);
    void *user;
} KlyUpscalerPlugin;

void kly_renderer_set_upscaler_plugin(KlyRenderer *r, const KlyUpscalerPlugin *plugin);
bool kly_renderer_has_upscaler_plugin(const KlyRenderer *r);

/* ---- Textures ---------------------------------------------------------------------
 * Keyed by asset GUID and reference counted: each zone that draws with a
 * texture holds a reference (kly_renderer_zone_adopt_textures), so a texture
 * is resident exactly while some resident zone uses it. Block-compressed
 * formats are uploaded as they are when the device supports them;
 * otherwise BC1-BC5 are decoded to RGBA8 on the CPU, and BC6H/BC7 (too
 * costly to decode at load) become a mid-grey placeholder with a warning.
 *
 * Without streaming every mip is uploaded at acquire (blocking). With
 * KlyRendererDesc.texture_streaming, acquiring never blocks: it returns a
 * stable "streamed" index (KLY_TEXTURE_STREAMED bit) that shaders resolve
 * through a residency table to the image holding the mips resident now.
 * Once per frame (the first kly_render_add_view of an RHI frame):
 *  - finished uploads are published (the table points at the new image;
 *    the previous one is destroyed once in-flight frames are done), and
 *    the frame's graph waits for them on the transfer queue;
 *  - each texture's need is the largest on-screen size (pixels) of the
 *    zones drawn with it in the last frame's views (their bounds projected
 *    by each view); its wanted first mip is the largest one not exceeding
 *    that need (with texture quality applied), the 128-pixel tail at least,
 *    so zones far away or out of view keep only small mips;
 *  - when the wanted mips exceed texture_budget, the least needed textures
 *    give up their largest mips first;
 *  - changes are loaded into a new image with just the wanted mips,
 *    starting at most upload_budget bytes per frame (downgrades first,
 *    then by need): the renderer's loader threads copy the mips (and
 *    decodes BCn the device can't sample) from the source into a host
 *    staging buffer, so mapped files page in off the main thread, and the
 *    first frame after it finished copies the staging buffer into the
 *    image on the transfer queue. Releasing a texture waits for its load.
 * Until its first upload finishes a texture samples as its material's
 * constant (white base colour, flat normal, no emission). Mip data comes
 * from KlyRenderTextureDesc.source when given (kept until the texture is
 * released, e.g. a mapped file), otherwise it is copied at acquire. */

typedef struct KlyTextureMip {
    const void *data;
    uint64_t size;
} KlyTextureMip;

/* Where a streamed texture's mips come from after acquire. */
typedef struct KlyTextureSource {
    void *user;
    /* Mip `mip` (0 = largest, tightly packed); valid until release. */
    bool (*mip)(void *user, uint32_t mip, KlyTextureMip *out);
    void (*release)(void *user); /* when the texture goes (also when acquire fails) */
} KlyTextureSource;

typedef struct KlyRenderTextureDesc {
    KlyFormat format;
    uint32_t width, height;
    uint32_t mip_count;
    const KlyTextureMip *mips; /* largest first, tightly packed (optional with a source) */
    const char *name;
    const KlyTextureSource *source; /* streaming: copied; NULL = copy the mips */
} KlyRenderTextureDesc;

/* Bit of a streamed texture index (see above). */
#define KLY_TEXTURE_STREAMED 0x80000000u

typedef struct KlyTextureResidency {
    bool streamed;
    uint32_t mip_count;      /* of the source (after texture quality) */
    uint32_t resident_mip;   /* first resident mip; mip_count = nothing resident yet */
    uint32_t wanted_mip;
    bool uploading;
    float need_px;           /* last frame's need */
    uint64_t bytes;          /* resident bytes */
} KlyTextureResidency;

bool kly_renderer_texture_residency(const KlyRenderer *r, uint64_t guid, KlyTextureResidency *out);
/* Blocks until the loader threads have read every load started so far and
 * every copy recorded so far has finished on the GPU, so a streaming step
 * takes a fixed number of frames however busy the machine is: a load
 * started in a frame is copied the next frame and published the frame
 * after. For tests and captures that count frames; nothing else needs it. */
void kly_renderer_wait_textures(KlyRenderer *r);
/* Resident bytes of every streamed texture, and of those still uploading. */
void kly_renderer_texture_memory(const KlyRenderer *r, uint64_t *resident, uint64_t *uploading);
void kly_renderer_set_texture_budget(KlyRenderer *r, uint64_t bytes);
/* The least on-screen size (pixels) streaming keeps texture `key` at, for
 * a texture drawn by something other than zones (whose views give zone
 * textures their need): model foliage, instanced across a terrain. 0 =
 * only what zones need. The budget still applies. */
void kly_renderer_texture_set_need_floor(KlyRenderer *r, uint64_t key, float px);

/* Takes a reference and returns the bindless index (streamed index with
 * streaming). A resident GUID ignores desc; otherwise the texture is
 * created from desc (NULL or invalid desc: KLY_BINDLESS_NONE and no
 * reference). Without streaming the upload blocks. */
uint32_t kly_renderer_texture_acquire(KlyRenderer *r, uint64_t guid, const KlyRenderTextureDesc *desc);
void kly_renderer_texture_release(KlyRenderer *r, uint64_t guid);
/* Bindless index of a resident texture (no reference taken), or NONE. */
uint32_t kly_renderer_texture_find(const KlyRenderer *r, uint64_t guid);
/* A colour grading LUT (KlyRenderGrade.lut) from a 2D strip: `size` slices
 * of size x size side by side (blue picks the slice, red runs along x, green
 * down y), RGBA8 display values, size*size*size*4 bytes. Uploaded at once
 * (blocking); the bindless index is valid until kly_renderer_lut_destroy or
 * the renderer goes. KLY_BINDLESS_NONE for a size outside 2..64. */
uint32_t kly_renderer_lut_create(KlyRenderer *r, const uint8_t *rgba, uint32_t size);
void kly_renderer_lut_destroy(KlyRenderer *r, uint32_t lut);
uint32_t kly_renderer_texture_count(const KlyRenderer *r);
/* Decodes BC1/BC3/BC4/BC5 (UNORM or sRGB) to RGBA8 (width*height*4 bytes).
 * False for other formats. */
bool kly_bc_decode_rgba8(KlyFormat format, const void *blocks, uint32_t width, uint32_t height, uint8_t *out);

/* ---- Shader-graph materials -----------------------------------------------------------
 * A material can draw with a shader compiled from a shader graph
 * (kly/shader_graph.h) instead of the built-in PBR shader: one SPIR-V
 * module implementing the material contract (shaders/kly_material.slang)
 * with the entry points vs_main, fs_lit, fs_basic, fs_depth, fs_mask,
 * vs_velocity and fs_velocity, used by every mesh pass (depth pre-pass,
 * shadows, lit FULL and BASIC passes, transparency, selection outlines,
 * motion vectors), so vertex offsets and alpha clipping hold in shadows
 * and depth too. Pipeline variants are created on first use per (pass,
 * pipeline key, shader); draw groups already split by material, so each
 * group binds its own shader's pipeline.
 *
 * Shaders are registered under a stable key (the graph's asset GUID); the
 * handle stays the same when the key is set again, so hot reload swaps the
 * pipelines under every material that uses it (frames in flight keep the
 * old ones). Materials whose shader is unset, cleared (a failed compile) or
 * whose pipeline fails to build draw with the built-in PBR shader from
 * their own factors.
 *
 * Material samplers: shaders pick one of KLY_MATERIAL_SAMPLER_* from the
 * renderer's sampler table (filter x address; linear repeat follows
 * render.anisotropy). Views carry presentation time (KlyRenderView.time_s)
 * and the camera's absolute position (wrapped every 4096 m) for them. */

enum {
    KLY_MATERIAL_SAMPLER_LINEAR_REPEAT,
    KLY_MATERIAL_SAMPLER_LINEAR_CLAMP,
    KLY_MATERIAL_SAMPLER_LINEAR_MIRROR,
    KLY_MATERIAL_SAMPLER_POINT_REPEAT,
    KLY_MATERIAL_SAMPLER_POINT_CLAMP,
    KLY_MATERIAL_SAMPLER_POINT_MIRROR,
    KLY_MATERIAL_SAMPLER_COUNT,
};

typedef struct KlyMaterialShaderDesc {
    const uint32_t *spirv; /* one module with every contract entry point */
    size_t size;           /* bytes */
    uint64_t tag;          /* identifies the code (kly_material_shader_tag); 0 = hash of the SPIR-V */
    const char *name;      /* debug name */
    /* KLY_MATERIAL_SHADER_* (kly/material.h): a vertex offset that uses
     * time is animated, so the velocity pass draws its materials in every
     * zone (motion vectors from the previous frame's offset) */
    uint32_t flags;
} KlyMaterialShaderDesc;

/* Creates or replaces the shader of `key`; returns its handle (never 0).
 * The SPIR-V is copied; the lit pipeline is built at once, and a failure
 * leaves the shader unavailable (its materials fall back). */
uint32_t kly_renderer_material_shader_set(KlyRenderer *r, uint64_t key, const KlyMaterialShaderDesc *desc);
/* Handle of a key (0 = never set). */
uint32_t kly_renderer_material_shader_find(const KlyRenderer *r, uint64_t key);
/* Drops the shader's code: its materials fall back until it is set again. */
void kly_renderer_material_shader_clear(KlyRenderer *r, uint64_t key);
/* True when the handle's shader draws (code set and its pipelines build). */
bool kly_renderer_material_shader_ready(const KlyRenderer *r, uint32_t handle);
/* The tag of the code set last (0 = none), and how many times it was set. */
uint64_t kly_renderer_material_shader_tag(const KlyRenderer *r, uint32_t handle);
uint32_t kly_renderer_material_shader_revision(const KlyRenderer *r, uint32_t handle);
/* The KLY_MATERIAL_SHADER_* flags of the code set last (0 = none). */
uint32_t kly_renderer_material_shader_flags(const KlyRenderer *r, uint32_t handle);
/* A parameter block: a storage buffer holding `words` (caller owns it; a
 * zone can own it with kly_renderer_zone_adopt_buffer). With async uploads
 * its copy goes with the next zone or standalone material table created
 * (which draws once both are resident), else at the next wait or frame. */
KlyBuffer kly_renderer_material_params_create(KlyRenderer *r, const uint32_t *words, uint32_t count);
/* Bindless index of a material sampler (KLY_MATERIAL_SAMPLER_*). */
uint32_t kly_renderer_material_sampler(const KlyRenderer *r, uint32_t which);

/* Materials over geometry another system draws (terrain layers,
 * kly/terrain_render.h): the shader's terrain-layer pipeline (entry points
 * vs_terrain_layer / fs_terrain_surface of the material contract: terrain
 * chunk vertices, the material's surface weighted by a splat layer's share
 * and added into the terrain's four surface targets, KLY_TERRAIN_SURFACE_
 * FORMAT, depth LESS_EQUAL without writing; the terrain lights the blended
 * surface once), 0 while the shader isn't available; its terrain-offset
 * compute pipeline (cs_terrain_offset: the material's vertex offset
 * weighted by the layer's share, added per tile vertex), 0 unless the
 * shader has a vertex offset; a material table in the
 * GPU layout the contract reads (caller owns the buffer); the draw sampler
 * (linear repeat, render.anisotropy) and this frame's streamed-texture
 * residency table (NONE without streaming) to pass along. */
KlyPipeline kly_renderer_terrain_layer_pipeline(KlyRenderer *r, uint32_t shader);
KlyPipeline kly_renderer_terrain_offset_pipeline(KlyRenderer *r, uint32_t shader);
/* Terrain foliage drawn with the material (vs_foliage + fs_lit: the shapes
 * placed on foliage instances, lit like a mesh, both faces, into the HDR
 * target, depth LESS_EQUAL written); 0 while the shader isn't available. */
KlyPipeline kly_renderer_foliage_pipeline(KlyRenderer *r, uint32_t shader);
/* Its depth-only variant (vs_foliage + fs_depth: the material's vertex
 * offset and alpha, clipped or, for transparent and dithered materials, as
 * coverage, shape the depth pre-passes and, with `shadow`, the shadow
 * views, with the renderer's caster bias); it reads the pass's view
 * constants (KlyRenderHookContext.view_constants, or the shadow view's,
 * KlyRenderHookShadow.view_constants). 0 for opaque materials without a
 * vertex offset (their plain shapes cast the same) or while unavailable. */
KlyPipeline kly_renderer_foliage_depth_pipeline(KlyRenderer *r, uint32_t shader, bool shadow);
/* Its motion vectors (vs_foliage_velocity + fs_velocity: the shapes with
 * this frame's offset and last frame's, the previous frame's inputs from
 * the view constants' VIEW_PREV; coverage cut as in the depth pass) into
 * the velocity target (RG16F, no depth attachment: the fragment shader
 * tests the view's depth, DrawPush.depth), for the hook's VELOCITY stage.
 * Foliage sways in the terrain's wind whatever its material, so every
 * material has one; 0 while unavailable. */
KlyPipeline kly_renderer_foliage_velocity_pipeline(KlyRenderer *r, uint32_t shader);
/* With async uploads (kly_renderer_set_async_uploads) the table, and the
 * parameter blocks still waiting for a zone, are staged and copied with
 * the next zone uploads (the next frame's first view,
 * kly_renderer_submit_uploads or kly_renderer_wait_resident); without, they
 * upload at once. Draw a table only while kly_renderer_material_table_ready.
 * With a graph it is true from the frame the table was made in: a copy not
 * submitted yet is submitted then, and the graph waits for it on the GPU
 * (the copy is a submission on the same queue, ahead of the frame's work),
 * so a terrain layer or foliage material never shows its fallback for a
 * frame and the CPU never waits. Without a graph: true once the copy has
 * finished. Destroy tables and their blocks with
 * kly_renderer_material_buffer_destroy (staged copies to them are dropped). */
KlyBuffer kly_renderer_material_table(KlyRenderer *r, const KlyMaterialDesc *materials, uint32_t count);
bool kly_renderer_material_table_ready(KlyRenderer *r, KlyBuffer table, KlyRenderGraph *g);
void kly_renderer_material_buffer_destroy(KlyRenderer *r, KlyBuffer b);
uint32_t kly_renderer_draw_sampler(const KlyRenderer *r);
uint32_t kly_renderer_residency_table(const KlyRenderer *r);

/* ---- Zones ------------------------------------------------------------------------- */

/* Uploads a batch with its material table: blocking, or with async
 * uploads (kly_renderer_set_async_uploads) staged in a host buffer and
 * copied by its own submission (ahead of the frame's graph, not waited
 * for) when the next frame's first view is added.
 * Views skip a zone until its copies have finished (residency), so nothing
 * draws before it is on the GPU; the first frame that draws it waits for
 * the transfer on every queue it uses. */
KlyRenderZone *kly_renderer_zone_create(KlyRenderer *r, const KlyZoneBatch *batch,
                                        const KlyMaterialDesc *materials, uint32_t material_count);
void kly_renderer_set_async_uploads(KlyRenderer *r, bool on);
bool kly_renderer_async_uploads(const KlyRenderer *r);
/* Wait until resident: submits the staged uploads at once (not at the next
 * frame) and blocks until every zone uploaded so far is on the GPU, so the
 * next frame draws all of them. Tests and captures call it where a frame
 * must show what was loaded before it (async uploads stay deterministic). */
void kly_renderer_wait_resident(KlyRenderer *r);
/* Submits the staged uploads now without waiting (as the next frame's
 * first view would): for tools whose frames may add no view. */
void kly_renderer_submit_uploads(KlyRenderer *r);
/* A hidden zone is skipped by every view (a skinned mesh until its first
 * skinning has written its vertices). */
void kly_renderer_zone_set_hidden(KlyRenderZone *z, bool hidden);
/* Groups of the zone's materials whose bit (1 << material, materials 0-63)
 * is set aren't drawn by any pass: a level of detail that drops a part of
 * a mesh (a character's hair locks) far away. 0 draws everything. */
void kly_renderer_zone_set_materials_hidden(KlyRenderZone *z, uint64_t mask);
/* A cross-fade between two such sets (a level of detail changing): while
 * 0 < t < 1 the groups of the `fade_out` materials draw a dithered 1 - t
 * of their pixels and those of the `fade_in` ones exactly the others, so
 * the two levels share every pixel once and the change doesn't pop (the
 * same dither as KlyViewZone.fade; shadows draw both). t outside (0, 1)
 * ends it. Not combined with a view zone's own fade (that one wins). */
void kly_renderer_zone_set_materials_fade(KlyRenderZone *z, uint64_t fade_out, uint64_t fade_in, float t);
/* Whether a zone's geometry is on the GPU (always, for blocking uploads). */
bool kly_renderer_zone_resident(const KlyRenderZone *z);
/* The zone takes over references the caller acquired (one per entry) and
 * releases them when it is destroyed. */
void kly_renderer_zone_adopt_textures(KlyRenderZone *z, const uint64_t *guids, uint32_t count);
/* The zone takes over a buffer (a material parameter block) and destroys it
 * with itself. */
void kly_renderer_zone_adopt_buffer(KlyRenderZone *z, KlyBuffer buffer);
void kly_renderer_zone_destroy(KlyRenderer *r, KlyRenderZone *z);
KlyAabb kly_renderer_zone_bounds(const KlyRenderZone *z);

/* Live material edits of an uploaded zone (hot reload of .kmat files):
 * kly_renderer_zone_update_materials replaces the zone's material table
 * (count must match): factors, textures, shader-graph shaders, parameter
 * block indices and pipeline flags (double-sided, alpha mask or blend: the
 * draw groups of a changed material are re-keyed, so it moves between the
 * opaque and transparent passes at once); frames in flight keep drawing
 * the old table. A zone owns
 * one parameter block per material (adopt_material_params destroys the
 * one it replaces, after in-flight frames) and the texture references the
 * block holds (adopt_material_textures releases those of the block it
 * replaces, so a texture stays resident only while some block or material
 * uses it), and holds a caller key per material (the material asset it
 * came from) for finding what to update. */
uint32_t kly_renderer_zone_material_count(const KlyRenderZone *z);
bool kly_renderer_zone_material(const KlyRenderZone *z, uint32_t index, KlyMaterialDesc *out);
bool kly_renderer_zone_update_materials(KlyRenderZone *z, const KlyMaterialDesc *materials, uint32_t count);
void kly_renderer_zone_adopt_material_params(KlyRenderZone *z, uint32_t index, KlyBuffer buffer);
void kly_renderer_zone_adopt_material_textures(KlyRenderZone *z, uint32_t index, const uint64_t *guids, uint32_t count);
void kly_renderer_zone_set_material_keys(KlyRenderZone *z, const uint64_t *keys, uint32_t count);
uint64_t kly_renderer_zone_material_key(const KlyRenderZone *z, uint32_t index);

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

/* ---- Moving geometry and motion vectors ---------------------------------------------
 * Zones are static by default. Dynamic and skinned meshes are zones whose
 * instances move: kly_renderer_zone_set_transforms replaces the model
 * matrices of instances [first, +count) (zone space, in batch instance
 * order) for the current RHI frame; the transforms they had in the
 * previous frame are kept, and a zone not moved in a frame holds still.
 * A view with history draws such zones into a velocity target (per-pixel
 * screen motion of the object: object and camera motion), which TAA
 * reprojects with and motion blur blurs along; everything else uses
 * camera motion from depth. Call before the frame's views are added.
 *
 * Skinning hook: kly_renderer_zone_prev_positions returns (creating it on
 * first use) a storage buffer of float4 per zone vertex that a skinning
 * pass fills each frame with the previous frame's deformed positions (mesh
 * space, xyz); the velocity pass reads it alongside the current positions
 * in the zone's vertex buffer (kly_renderer_zone_vertices, KlyGpuVertex),
 * which the skinning pass writes. Both are read by the view's passes as
 * SHADER_READ: a skinning pass in the same graph imports them (or uploads
 * before the graph runs). */
bool kly_renderer_zone_set_transforms(KlyRenderZone *z, uint32_t first, uint32_t count, const KlyMat4 *transforms);
/* Per-instance visibility (timeline activation tracks on batched static
 * meshes): a hidden instance (KLY_GPU_INSTANCE_HIDDEN) is skipped by the
 * cull pass and draws nothing in any pass. The first hide makes the zone
 * use the dynamic path above (host copies of its instances, written again
 * only when they change). kly_renderer_zone_instances_of finds the
 * instances cooked with an entity's GUID (merged geometry has none): up to
 * cap written, the count returned. */
bool kly_renderer_zone_set_instance_hidden(KlyRenderZone *z, uint32_t instance, bool hidden);
bool kly_renderer_zone_instance_hidden(const KlyRenderZone *z, uint32_t instance);
/* An entity merged into the zone's geometry (KlyZoneBatch.entity_ranges),
 * hidden at once without a recook: its vertex ranges (with their morph and
 * attribute data) are copied aside on the GPU and zeroed, so every
 * triangle of it, of every LOD level, collapses to a point and draws
 * nothing in any pass; shown again, the exact bytes are copied back. Each
 * change is a small transfer submitted ahead of the next frame on the
 * graphics queue (the frame's graph waits for it). Returns the ranges the
 * entity has in the zone (0: none merged here). */
uint32_t kly_renderer_zone_set_entity_hidden(KlyRenderZone *z, uint64_t guid, bool hidden);
bool kly_renderer_zone_entity_hidden(const KlyRenderZone *z, uint64_t guid);
/* The instance's previous transform becomes its current one (call after
 * this frame's kly_renderer_zone_set_transforms): no motion vector this
 * frame, for an instance that now stands for something else (a pooled
 * slot taken by another entity). Hidden instances are left out of the
 * zone's bounds. */
void kly_renderer_zone_cut_motion(KlyRenderZone *z, uint32_t instance);
uint32_t kly_renderer_zone_instances_of(const KlyRenderZone *z, uint64_t guid, uint32_t *out, uint32_t cap);
KlyBuffer kly_renderer_zone_prev_positions(KlyRenderZone *z);
KlyBuffer kly_renderer_zone_vertices(const KlyRenderZone *z);
uint32_t kly_renderer_zone_vertex_count(const KlyRenderZone *z);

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
    /* World-shift geometry morphing: how far the zone's paired meshes have
     * turned into their pair's shape, 0..1 (0 = as authored). */
    float morph;
    /* Placement (portal ghosts: an object straddling a portal drawn again
     * at the link transform): with `placed`, `placement` (a rigid
     * transform) moves the zone's geometry before `offset`, in every pass
     * (culling, depth, shadows, lit, velocity, outlines); with `clip`,
     * only the part where dot(clip_plane.xyz, p) + clip_plane.w >= 0 (p
     * camera-relative, after offset) is drawn (hardware clip distance). An
     * unplaced zone can be clipped too (the original, cut at the portal). */
    bool placed, clip;
    KlyMat4 placement;
    KlyVec4 clip_plane;
    uint32_t flags; /* KlyViewZoneFlags */
    /* Last frame's placement of a placed zone (a moving portal): the
     * velocity pass moves the previous position with it, so a placed copy
     * gets the motion of its placement too. Without it the previous
     * position uses `placement` (a still placement). Transparent groups of
     * a placed zone are sorted by their placed bounds. */
    bool has_prev_placement;
    KlyMat4 prev_placement;
} KlyViewZone;

typedef enum KlyViewZoneFlags {
    /* Drawn only into shadow maps (the view's sun cascades and local
     * shadows): it casts but is not seen, nor depth-tested against. */
    KLY_VIEW_ZONE_SHADOW_ONLY = 1u << 0,
    /* Never drawn into shadow maps: seen, casts nothing. */
    KLY_VIEW_ZONE_NO_SHADOW = 1u << 1,
} KlyViewZoneFlags;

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

/* ---- Sky, environment lighting and colour grading ----------------------------------
 * A stylized procedural atmosphere: a zenith-to-horizon gradient with
 * Rayleigh- and Mie-flavoured colours, a sun disc with a soft glow, horizon
 * haze and a painterly cloud layer (two octaves of value-noise fbm with soft
 * edges, drifting with presentation time). The sun's position comes from a
 * time of day or a direction; its elevation drives every colour (midday,
 * golden hour, dusk, night).
 *
 * kly_sky_model derives everything a view lights with from one KlySkyDesc,
 * on the CPU, once when the settings change: the sun's radiance (sunlight
 * through the air mass of its elevation), the gradient's colours, the
 * clouds' lit and shaded colours, and the diffuse ambient as second-order
 * spherical harmonics projected from the same sky function (clouds by their
 * average cover), so the ambient matches the sky that is drawn. The sky pass,
 * the specular reflections of mesh materials and terrain, and the volumetric
 * fog's ambient (the horizon colour unless KlyRenderFog.color says
 * otherwise) all read the model through the view constants. Plain float
 * math in a fixed order: the same desc gives the same model on a platform.
 * Presentation only. */

typedef struct KlySkyDesc {
    /* The sun: time_of_day (hours, 0..24, 12 = noon) moves it along a day
     * arc rising in the east (+X turned by sun_azimuth degrees about +Y),
     * culminating at sun_elevation degrees above the horizon towards +Z
     * (turned likewise) and setting in the west; a negative time_of_day
     * uses sun_direction (towards the sun) instead. */
    float time_of_day;
    float sun_azimuth;
    float sun_elevation;
    KlyVec3 sun_direction;
    float turbidity;          /* haze: 1 clear .. 10 milky; whiter horizon, wider sun glow */
    KlyVec3 zenith_tint;      /* multipliers on the derived colours */
    KlyVec3 horizon_tint;
    KlyVec3 ground_albedo;    /* the ground below the horizon (it bounces sun and sky) */
    KlyVec3 sun_tint;
    float sun_intensity;      /* multiplier on the sun's radiance */
    float ambient;            /* multiplier on the diffuse ambient */
    float cloud_coverage;     /* 0 clear .. 1 overcast */
    float cloud_scale;        /* size of the cloud shapes (1 = default, larger = bigger clouds) */
    float cloud_speed;        /* drift in m/s at cloud height (presentation time) */
    float cloud_direction;    /* drift heading, degrees about +Y from +X */
    /* Shadows the clouds cast on the ground (0 none .. 1 dark), the
     * pattern of the sky's clouds as they drift (the sky then follows the
     * camera's position, so a cloud overhead shades the ground below it). */
    float cloud_shadows;
} KlySkyDesc;

/* What a view lights with (kly_sky_model); KlyRenderView.sky. */
typedef struct KlySkyModel {
    KlyVec3 sun_direction;    /* towards the sun, unit */
    KlyVec3 sun_radiance;     /* the sun as a light (shading units, see lighting.slang) */
    KlyVec3 sun_disc;         /* radiance of the drawn disc */
    float sun_cos;            /* cosine of the disc's angular radius */
    KlyVec3 zenith, horizon;  /* gradient radiance */
    KlyVec3 ground;           /* radiance of the ground below the horizon */
    KlyVec3 glow;             /* Mie glow around the sun (peak radiance) */
    float glow_g;             /* its Henyey-Greenstein-like sharpness, 0..1 */
    float haze;               /* exponent of the horizon blend (lower = more haze up the sky) */
    KlyVec3 cloud_lit, cloud_shade; /* cloud colours on the sun side and in their shadow */
    float cloud_coverage, cloud_scale, cloud_speed, cloud_direction;
    float cloud_mean;         /* average cover over the sky (what the ambient sees) */
    float cloud_shadows;      /* KlySkyDesc.cloud_shadows */
    /* Diffuse ambient: a white Lambertian surface facing n reflects
     * sum_i sh[i] * basis_i(n) (cosine-convolved, ambient strength folded
     * in; basis 1, y, z, x, xy, yz, 3z^2 - 1, xz, x^2 - y^2). */
    KlyVec3 sh[9];
    KlyVec3 fog;              /* fog's ambient in-scattering: the average horizon */
} KlySkyModel;

/* Painterly defaults: mid-afternoon (15.5 h), noon sun at 58 degrees, light
 * haze, a few soft clouds. */
void kly_sky_desc_default(KlySkyDesc *out);
/* The sun direction a desc places (towards the sun, unit). */
KlyVec3 kly_sky_sun_direction(const KlySkyDesc *d);
void kly_sky_model(const KlySkyDesc *d, KlySkyModel *out);
/* Radiance of the sky towards a direction as the CPU sees it: what the sky
 * pass draws with the clouds replaced by their average cover and without
 * the sun disc (what the ambient is projected from). */
KlyVec3 kly_sky_radiance(const KlySkyModel *m, KlyVec3 dir);
/* The ambient a white Lambertian surface facing n reflects (sh). */
KlyVec3 kly_sky_ambient(const KlySkyModel *m, KlyVec3 n);

/* ---- Celestial skies (kly/celestial.h) ----
 * A world with a celestial system lights and draws its sky from the
 * bodies it holds at a time: kly_sky_celestial turns a KlyCelestialState
 * into the sky model (every sun's light scattered into the gradient,
 * coloured by its spectrum, the glow of the brightest), the bodies drawn
 * in the sky (sun discs with limb darkening, corona and spots; moons lit
 * by their lights, any phase, textured or with procedural seas, round or
 * any shape; stars) and the directional lights: every visible sun and
 * moon through the air mass of its elevation, brightest first. The first
 * is the view's sun (sun_direction, sun_color: the main cascades); the
 * rest go to KlyRenderView.suns, where the first that casts shadows gets
 * cascades of its own (two suns, two shadows). Presentation only. */

#define KLY_RENDER_MAX_SUNS 4u       /* directional lights besides the view's sun */
#define KLY_SKY_MAX_BODIES 16u
#define KLY_SKY_MAX_SHAPES 4 /* shaped moons a view draws */

typedef struct KlyRenderSun {
    KlyVec3 direction;   /* towards the light, unit */
    KlyVec3 color;       /* radiance, like KlyRenderView.sun_color */
    bool shadows;        /* the first such gets cascades */
} KlyRenderSun;

typedef enum KlySkyBodyKind { KLY_SKY_BODY_SUN, KLY_SKY_BODY_MOON } KlySkyBodyKind;

typedef struct KlySkyBody {
    uint32_t kind;          /* KlySkyBodyKind */
    KlyVec3 direction;      /* towards it, unit */
    float angular_radius;   /* radians */
    KlyVec3 color;          /* suns: disc radiance; moons: albedo colour */
    /* suns */
    float limb_darkening, corona, spots;
    uint32_t seed;
    KlyVec3 glow;           /* its scattered glow in the sky (peak radiance) */
    float glow_g;
    /* moons: body frame, lights (from it towards the light; radiance), look */
    KlyVec3 axis_x, axis_y, axis_z;
    KlyVec3 light_direction, light_color;
    KlyVec3 light2_direction, light2_color;
    uint32_t texture;       /* bindless image (equirectangular albedo), KLY_BINDLESS_NONE = procedural seas */
    uint32_t shape;         /* kly_renderer_sky_shape handle, KLY_BINDLESS_NONE = a sphere */
    uint32_t maria;
} KlySkyBody;

typedef struct KlySkyCelestial {
    uint32_t body_count;
    KlySkyBody bodies[KLY_SKY_MAX_BODIES];
    uint32_t stars;         /* KlyCelestialStarKind */
    KlyVec3 star_rotation[3]; /* KlyCelestialState.star_rotation */
    float star_brightness, star_limit, star_density, twinkle;
    uint32_t star_seed;
} KlySkyCelestial;

/* Everything a view of a celestial sky needs. `base` supplies the haze,
 * tints, ambient, clouds and ground; `st` the bodies (kly_celestial_eval at
 * the view's position); moon textures and shapes are left NONE (the
 * caller resolves them). The view's sun is written to *sun_direction and
 * *sun_color, the other lights to suns (at most KLY_RENDER_MAX_SUNS;
 * returns how many). */
uint32_t kly_sky_celestial(const KlySkyDesc *base, const KlyCelestialDesc *cd, const KlyCelestialState *st, KlySkyModel *model,
                           KlySkyCelestial *sky, KlyVec3 *sun_direction, KlyVec3 *sun_color, KlyRenderSun *suns);
/* Moon radii (kly_celestial_shape_*) for the sky shader, kept by the
 * renderer under `key` (made once) and uploaded with the frame's bodies;
 * returns the shape's handle (KlySkyBody.shape). NULL radii only look the
 * key up (NONE when it isn't there). A view draws up to
 * KLY_SKY_MAX_SHAPES shaped moons, the rest round.
 * kly_sky_moon_shape (render_assets.h) bakes a moon's. */
uint32_t kly_renderer_sky_shape(KlyRenderer *r, uint64_t key, const float *radii);

/* Colour grading of a view (KlyRenderView.grade), applied in the tonemap
 * pass: white balance (temperature, tint), saturation and contrast (about
 * mid grey, in log space) on the exposed scene colour before the filmic
 * curve; lift, gamma and gain on the display values after it; then an
 * optional 3D LUT (render.post.grading = full). */
typedef struct KlyRenderGrade {
    KlyVec3 lift;             /* added to the shadows (0 = none) */
    KlyVec3 gamma;            /* midtones: display value ^ (1 / gamma) (1 = none) */
    KlyVec3 gain;             /* multiplier (1 = none) */
    float saturation;         /* 1 = unchanged, 0 = grey */
    float contrast;           /* 1 = unchanged */
    float temperature;        /* -1 cool .. 1 warm (0 = neutral) */
    float tint;               /* -1 green .. 1 magenta (0 = neutral) */
    /* A LUT from kly_renderer_lut_create, KLY_BINDLESS_NONE = none: display
     * values in, display values out, blended by lut_strength. */
    uint32_t lut;
    uint32_t lut_size;        /* cells per side */
    float lut_strength;       /* 0..1 */
} KlyRenderGrade;

/* No change (the LUT off). */
void kly_render_grade_identity(KlyRenderGrade *out);
/* The painterly default: slightly warm, soft contrast, gentle saturation. */
void kly_render_grade_default(KlyRenderGrade *out);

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
 *   LOCAL_SHADOW  the same for the point/spot shadow atlas tiles.
 *   OPAQUE  after the opaque pass: shade into `color` (HDR) with depth test
 *           LESS_EQUAL against `depth`. `view_constants` is the view's
 *           RenderGpuView (shaders/render_common.slang, VIEW_*): sun, the
 *           cascades, cluster light lists, the shadow atlases and the AO
 *           texture are reached through it (shaders/lighting.slang), so a
 *           pass must declare reads of every non-zero handle below.
 *
 * `proj` is the projection the view rasterises with (jittered under TAA). */
typedef enum KlyRenderHookStage {
    KLY_RENDER_HOOK_DEPTH,
    KLY_RENDER_HOOK_SHADOW,
    KLY_RENDER_HOOK_OPAQUE,
    /* after the point/spot shadow atlas: draw depth into `shadow->atlas`,
     * one viewport per tile (perspective `view_proj`), like SHADOW */
    KLY_RENDER_HOOK_LOCAL_SHADOW,
    /* after the view's velocity pass, when the view has a history, motion
     * vectors are wanted (temporal AA or upscaling, motion blur) and
     * KlyRenderView.hook_motion asks for it: draw motion vectors of
     * geometry that moves on its own (animated vertex offsets) into
     * `color` (RG16F, previous minus current NDC, unjittered; loaded,
     * no depth attachment) where it is the visible surface of `depth`
     * (read it as a texture); `view_constants` (VIEW_UNJIT_VP, VIEW_PREV_VP
     * with the camera's motion folded in) and `prev_view_constants` (the
     * previous frame's time, camera, eye and view: what last frame's
     * offsets were evaluated with) are read. Texels nothing writes take
     * the camera's motion from depth. */
    KLY_RENDER_HOOK_VELOCITY,
} KlyRenderHookStage;

/* Shadow views of one atlas: the sun cascades (SHADOW) or the tiles of
 * shadowed point (six) and spot (one) lights (LOCAL_SHADOW). */
#define KLY_RENDER_MAX_SHADOW_VIEWS 16u
typedef struct KlyRenderHookShadow {
    KlyRgTexture atlas;
    uint32_t cascade_count; /* views */
    KlyMat4 view_proj[KLY_RENDER_MAX_SHADOW_VIEWS]; /* camera-relative -> clip */
    KlyRect rect[KLY_RENDER_MAX_SHADOW_VIEWS];      /* atlas pixels */
    /* Each shadow view's constants in the material contract's layout: the
     * main view's (time, camera, eye, screen) with the view's matrices,
     * what the renderer's own shadow passes bind for shader-graph
     * materials (alpha clipping, vertex offsets). */
    KlyRgBuffer view_constants[KLY_RENDER_MAX_SHADOW_VIEWS];
    float depth_bias, depth_bias_slope;
} KlyRenderHookShadow;

typedef struct KlyRenderHookContext {
    KlyRenderHookStage stage;
    KlyRgTexture color, depth;
    KlyMat4 view, proj;
    uint32_t width, height;
    const KlyRenderHookShadow *shadow; /* SHADOW only */
    /* OPAQUE: lighting resources (0 when absent); DEPTH: view_constants
     * too (presentation time and camera, e.g. for vertex offsets) */
    KlyRgBuffer view_constants;
    KlyRgBuffer lights, cluster_counts, cluster_indices, shadow_tiles;
    KlyRgTexture sun_shadows, local_shadows, ao;
    /* VELOCITY: the previous frame's constants (see the stage) */
    KlyRgBuffer prev_view_constants;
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
    /* Ambient light the fog scatters (before albedo); 0 = the sky's
     * horizon (KlySkyModel.fog), without a sky the hemisphere ambient. */
    KlyVec3 color;
} KlyRenderFog;

/* The lighting environment of a world as authored: the `environment` node
 * of its .kworld (kly_environment_read / _write), which KlyEnvironment
 * components may override (runtime.h):
 *
 *   environment {
 *       exposure 1.0
 *       fog density=0.004 height_falloff=0.05 base_height=0 anisotropy=0.6 distance=150 {
 *           albedo 0.9 0.9 1.0
 *           color 0.8 0.85 0.9           // ambient it scatters; absent = the sky's horizon
 *       }
 *       sky time_of_day=15.5 sun_azimuth=0 sun_elevation=58 turbidity=2.5 sun_intensity=1 ambient=1 {
 *           sun_direction 0.35 1 0.55    // used with time_of_day=-1
 *           sun_tint 1 1 1
 *           zenith 1 1 1                 // tints
 *           horizon 1 1 1
 *           ground 0.15 0.14 0.11        // albedo
 *           clouds coverage=0.35 scale=1 speed=4 direction=30 shadows=0.6
 *       }
 *       celestial world="sphere" { ... }  // kly/celestial.h (celestial_desc.c has the node)
 *       grade preset="painterly" saturation=1.06 contrast=0.9 temperature=0.12 tint=0.02 lut=0x... lut_strength=1 {
 *           lift 0.012 0.01 0.016
 *           gamma 1 1 1
 *           gain 1 0.99 0.97
 *       }
 *   }
 *
 * Everything is optional: a missing value keeps the default (the sky of
 * kly_sky_desc_default, the painterly grade; preset="neutral" starts the
 * grade from no change instead, `grade off=#true` turns it off). The LUT
 * is an image asset (a 2D strip, see kly_renderer_lut_create). */
typedef struct KlyEnvironmentDesc {
    KlyRenderFog fog;
    float exposure;        /* 0 = 1 */
    KlySkyDesc sky;
    bool grading;          /* false: no grade */
    KlyRenderGrade grade;  /* lut stays KLY_BINDLESS_NONE: grade_lut names it */
    uint64_t grade_lut;    /* image asset GUID, 0 = none */
    /* The world's suns, moons, stars, calendar and tides (kly/celestial.h);
     * when enabled it places the sun instead of the sky's time of day. */
    KlyCelestialDesc celestial;
} KlyEnvironmentDesc;

struct KlyKdlDoc;
struct KlyKdlNode;
void kly_environment_default(KlyEnvironmentDesc *out);
/* Fills out from an `environment` node (NULL: the defaults). */
void kly_environment_read(const struct KlyKdlNode *env, KlyEnvironmentDesc *out);
/* Appends an `environment` node with every value to parent (NULL = the
 * document's root); reading it back gives the same desc. */
struct KlyKdlNode *kly_environment_write(const KlyEnvironmentDesc *e, struct KlyKdlDoc *doc, struct KlyKdlNode *parent);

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
    uint32_t sets;            /* 2: a second sun's cascades sit to the right (the atlas is twice as wide) */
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
    /* The view's colour stops before bloom and tonemapping: the exposed
     * linear HDR image (KLY_RENDER_HDR_FORMAT), finished by
     * kly_render_add_view_upscale. Views drawn for temporal upscaling get
     * this by themselves; set it on the views composited into one (portal
     * views, a world shift's source view) so the composite stays linear. */
    KLY_VIEW_LINEAR = 1u << 6,
    /* With KLY_VIEW_AUTO_EXPOSURE and KLY_VIEW_LINEAR: the view doesn't
     * meter its own image; kly_render_add_view_metering meters the image
     * composited from it (portal views, a world shift), so the exposure
     * follows what the camera sees through a portal too. */
    KLY_VIEW_METER_LATER = 1u << 7,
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
    /* The hook draws motion vectors (KLY_RENDER_HOOK_VELOCITY): its
     * geometry animates vertices (terrain waves, wind in foliage). */
    bool hook_motion;
    KlyRenderFog fog;
    KlyRenderFocus focus;
    /* Sun cascades of another view (the main camera) used instead of
     * rendering its own by a KLY_VIEW_REDUCED view of the same world;
     * camera_position maps between the two views' spaces. */
    const KlyRenderSharedShadows *shared_shadows;
    /* Another view's auto exposure this frame (its KlyViewOutputs.exposure),
     * applied instead of measuring and adapting one of its own, for a view
     * that is part of what that view's camera sees (a portal): it is exposed
     * as the viewer's eye is. Used when the view has KLY_VIEW_AUTO_EXPOSURE. */
    KlyRgBuffer shared_exposure;
    /* Textures written earlier in this graph that the view's materials
     * sample through bindless indices (world-space UI panels): the lit
     * passes declare reads of them so the graph orders and transitions them. */
    const KlyRgTexture *material_textures;
    uint32_t material_texture_count;
    /* The procedural sky (kly_sky_model): drawn behind everything (unless
     * KLY_VIEW_NO_SKY), the specular environment of every lit surface and
     * the source of the diffuse ambient (sh) and fog colour. The view's
     * sun_direction and sun_color still light it (set them from the model).
     * NULL = the plain sky: a gradient from clear_color, hemisphere ambient
     * from ambient and ground_ambient. */
    const KlySkyModel *sky;
    /* Colour grading (render.post.grading); NULL = none. */
    const KlyRenderGrade *grade;
    /* Light and reflection probes (kly_probe_system_prepare): the diffuse
     * ambient and the reflections of surfaces inside their volumes come
     * from what the probes saw (walls and ceilings shut the sky out); NULL
     * = the sky everywhere. */
    const struct KlyRenderProbes *probes;
    /* More directional lights (other suns, moons: kly_sky_celestial),
     * lighting everything the view's sun does; the first with shadows
     * gets its own cascades (not in reduced views). */
    const KlyRenderSun *suns;
    uint32_t sun_count;     /* at most KLY_RENDER_MAX_SUNS are used */
    /* Bodies and stars drawn in the sky (with `sky`); NULL = none. */
    const KlySkyCelestial *celestial;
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
    KlyRgTexture velocity;     /* moving zones' (and the hook's) screen motion (RG16F, NDC: previous - current; 0 = none drawn) */
    KlyRgBuffer view_constants; /* the view's constants (VIEW_*), for passes after it (temporal upscaling) */
    KlyVec2 jitter_px;          /* the sub-pixel jitter it was drawn with */
    bool temporal;              /* drawn for temporal upscaling (jittered, no TAA) */
    bool linear;                /* color is exposed linear HDR (KLY_VIEW_LINEAR; temporal upscaling) */
    bool bloom;                 /* linear views: bloom when finished (the view's settings) */
    bool fxaa, sharpen;         /* linear views: FXAA, TAA sharpening when finished at the same size */
    uint32_t frame;             /* the view's frame (film grain when finished) */
    KlyMat4 view, proj;         /* unjittered */
    /* Last frame's unjittered view-projection in this frame's camera-relative
     * space (camera motion folded in; = proj * view without a history):
     * motion of composited views (portals). */
    KlyMat4 prev_view_proj;
    KlyRenderSharedShadows sun_shadows; /* for kly_render_add_view of reduced views */
    /* KLY_VIEW_METER_LATER: the metering left to kly_render_add_view_metering
     * (seconds to adapt over, < 0 = snap) */
    bool meter_later;
    float adapt_dt;
} KlyViewOutputs;

/* ---- Light probes ------------------------------------------------------------------
 * Indirect light that knows walls (render_probes.c). A probe grid fills a
 * box with probes a few metres apart; each sees the scene around it (six
 * small views of it rendered from its position, lit like the camera's view)
 * and keeps second-order harmonics of the light bounced off surfaces and of
 * how much sky it sees. Lit surfaces inside take their diffuse ambient from
 * the nearest probes (the sky's ambient as the visible sky lets it through,
 * plus the bounce) instead of the open sky, so a room is dark where the
 * sky doesn't reach it. A reflection probe captures its surroundings into
 * an octahedral map (and two blurred levels) that surfaces inside its box
 * reflect, corrected for the box (parallax); without one, a surface in a
 * grid has its sky reflection dimmed by the probes' occlusion.
 *
 * Captures are progressive: each frame re-renders a budget of probes, the
 * new and the stale first (a changed lighting hash, e.g. the time of day,
 * makes every probe stale; the sky's own share follows the sky at once).
 * A budget of KLY_PROBE_BAKE captures every probe again this frame (each
 * bake a bounce more: bake two or three frames in a row). Captures draw
 * the view's zones and lights (not its hook's geometry, such as terrain),
 * the sun's shadows of the camera's view (`shadows`), no point or spot
 * shadows, and the probes as they were (light bounces once more per round).
 * Output is deterministic for the same captures in the same order. */
typedef enum KlyProbeKind { KLY_PROBE_GRID, KLY_PROBE_REFLECTION } KlyProbeKind;

typedef struct KlyProbeDesc {
    uint64_t id;            /* stable key (an entity's GUID) */
    KlyProbeKind kind;
    KlyVec3 center;         /* camera-relative (this frame) */
    KlyVec3 half_extents;   /* the volume (grid) or the influence box (reflection) */
    float spacing;          /* grids: metres between probes (0 = 2); reflection: the box's blend band (0 = 0.5) */
    uint32_t revision;      /* bumped when it moves or changes: recaptured at once */
} KlyProbeDesc;

typedef struct KlyRenderProbes {
    uint32_t table;         /* bindless index of this frame's probe table (KLY_BINDLESS_NONE = none) */
    uint32_t grid_count, reflection_count;
    /* where the view's origin is in the table's space (camera-relative to
     * the frame's camera): 0 for the main view, the probe's position for
     * its captures */
    KlyVec3 origin;
    /* what the lit passes read (graph resources, for ordering) */
    const KlyRgBuffer *buffers;
    uint32_t buffer_count;
    const KlyRgTexture *textures;
    uint32_t texture_count;
} KlyRenderProbes;

typedef struct KlyProbeStats {
    uint32_t grids, reflections, probes; /* live this frame */
    uint32_t captured;                   /* captures this frame */
    uint32_t pending;                    /* probes still waiting for this lighting */
} KlyProbeStats;

#define KLY_PROBE_BAKE UINT32_MAX
#define KLY_PROBE_MAX_GRIDS 16u
#define KLY_PROBE_MAX_REFLECTIONS 16u

typedef struct KlyProbeSystem KlyProbeSystem;
KlyProbeSystem *kly_probe_system_create(KlyRenderer *r);
void kly_probe_system_destroy(KlyProbeSystem *ps);
/* This frame's probes (camera-relative, up to the maxima above): creates
 * new ones, drops those not given, imports the data into `g` and returns
 * what views bind (KlyRenderView.probes; valid until the next prepare). */
const KlyRenderProbes *kly_probe_system_prepare(KlyProbeSystem *ps, KlyRenderGraph *g, const KlyProbeDesc *probes,
                                                uint32_t count);
/* Adds this frame's captures after `scene` (the camera's view, already
 * added: its zones, lights, sky, fog, exposure) with its sun shadows
 * (`shadows`, may be NULL: unshadowed), `lighting` a hash of the light
 * (stale probes are recaptured first) and `budget` captures (a reflection
 * probe counts as four; KLY_PROBE_BAKE = all). */
void kly_probe_system_capture(KlyProbeSystem *ps, KlyRenderGraph *g, const KlyRenderView *scene,
                              const KlyRenderSharedShadows *shadows, uint64_t lighting, uint32_t budget);
KlyProbeStats kly_probe_system_stats(const KlyProbeSystem *ps);
/* A hash of what lights a view (sun, sky, ambient, lights; coarsely, so a
 * slowly moving sun changes it every few tenths of a degree): the
 * `lighting` of kly_probe_system_capture. */
uint64_t kly_probe_lighting_hash(const KlyRenderView *v);
/* A grid's probe count along each axis for its half extents and spacing. */
void kly_probe_grid_dims(KlyVec3 half_extents, float spacing, uint32_t dims[3]);

/* Temporal state of one view. */
KlyViewHistory *kly_view_history_create(KlyRenderer *r);
void kly_view_history_destroy(KlyRenderer *r, KlyViewHistory *h);
/* Forgets previous frames, the adapted exposure too (a new game or view). */
void kly_view_history_reset(KlyViewHistory *h);
/* A camera cut (a portal crossing, a teleport): the temporal history is
 * dropped as by kly_view_history_reset, but the adapted exposure carries
 * over, so the eye adapts to the new place instead of snapping to it. */
void kly_view_history_cut(KlyViewHistory *h);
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

/* A world's post-process during a shift: desaturation (0..1), then a tint
 * multiplier ((1, 1, 1) = none), read through a ripple of distortion
 * (amplitude in uv, 0 = none). */
typedef struct KlyShiftPost {
    float desaturate;
    float distortion;
    KlyVec3 tint;
} KlyShiftPost;

typedef struct KlyShiftComposite {
    KlyRgTexture from_color, from_depth;
    KlyRgTexture to_color, to_depth;
    float t; /* 0 = from, 1 = to */
    KlyShiftEffect effect;
    KlyVec2 center;
    /* Effect parameters (0 = default). Heat haze: x = amplitude in uv
     * (0.02), y = ripple frequency (40). Custom: the effect's extra curves. */
    KlyVec4 params;
    /* A custom composite registered with kly_renderer_shift_shader (NULL =
     * the built-in `effect`); one that isn't registered draws as a crossfade. */
    const char *custom;
    /* Each world's post-process (a .kfx `post`, already scaled by the
     * blend), applied to its view before the composite (custom composites
     * get it through the module's colour reads); none unless post is set. */
    bool post;
    KlyShiftPost from_post, to_post;
    /* Motion (kly_render_add_shift_velocity): the destination view's motion
     * vectors (0 = none) and constants (its current and last frame's
     * matrices, which the source view shares: the same camera). */
    KlyRgTexture to_velocity;
    KlyRgBuffer view_constants;
} KlyShiftComposite;

/* World-shift blend of two views of the same camera into a new texture
 * (in the views' format: display values, or linear HDR for KLY_VIEW_LINEAR
 * views). */
KlyRgTexture kly_render_add_shift_composite(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c);
/* The composite's motion vectors (RG16F, the view's velocity format): each
 * pixel reprojected with the depth and motion of the view it shows most
 * (the effect's mask; custom composites the cross-fade's), for temporal
 * upscaling. 0 without view_constants. */
KlyRgTexture kly_render_add_shift_velocity(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c);

/* ---- Custom shift composites ----------------------------------------------------------
 * A .kfx effect can name its own composite shader (`composite "<name>"`):
 * a Slang file that imports the module `kly_shift` (its source is
 * kly_render_shift_shader_module(); write it next to the file, or on the
 * include path, when compiling) and defines the entry point
 *
 *     [shader("fragment")]
 *     float4 fs_composite(float4 pos : SV_Position) : SV_Target
 *
 * compiled to SPIR-V for the fragment stage (slangc -target spirv -entry
 * fs_composite -stage fragment -matrix-layout-column-major). It runs once
 * per output pixel (pos.xy = pixel centre) and returns the blended colour
 * in the views' format (display values, after post-processing; under
 * temporal upscaling exposed linear HDR, before bloom and tonemapping).
 * The module gives it both views of the camera and the blend state:
 * from_color / to_color (texel loads, or bilinear by uv; each world's
 * post-process already applied), from_depth /
 * to_depth (1 = background), shift_t() (the "t" curve), shift_params()
 * (the effect's extra curves in file order), shift_center() (the player on
 * screen, uv) and shift_size() (pixels). Nothing else may be bound: every
 * input comes through the module. The runtime compiles the shaders of the
 * effects it loads (kly/runtime.h). */
const char *kly_render_shift_shader_module(void);
/* Creates (or replaces) the composite pipeline of `name` from SPIR-V. */
bool kly_renderer_shift_shader(KlyRenderer *r, const char *name, const uint32_t *spirv, size_t size);
bool kly_renderer_has_shift_shader(const KlyRenderer *r, const char *name);

KLY_EXTERN_C_END

#endif
