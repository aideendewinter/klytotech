/* Render module internals, shared by the files in engine/render only.
 *
 *   render_cook.c      zone batching (CPU)
 *   render_hlod.c      HLOD baking (CPU)
 *   render_cull.c      CPU culling references, HiZ pyramid
 *   render_renderer.c  renderer, pipelines, settings, zones, view history
 *   render_texture.c   GUID-keyed texture residency, BCn decode
 *   render_light.c     cascades, jitter, light packing (CPU)
 *   render_frame.c     view subgraphs: culling, depth, shadows, lit passes
 *   render_post.c      TAA, bloom, tonemapping, FXAA
 *   render_assets.c    cooked models/images -> batches, materials, textures */
#ifndef KLY_RENDER_INTERNAL_H
#define KLY_RENDER_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"

#include <stddef.h>

_Static_assert(sizeof(KlyGpuVertex) == 32, "KlyGpuVertex layout is shared with shaders");
_Static_assert(sizeof(KlyGpuCluster) == 64, "KlyGpuCluster layout is shared with shaders");
_Static_assert(sizeof(KlyGpuInstance) == 96, "KlyGpuInstance layout is shared with shaders");
_Static_assert(sizeof(KlyDrawItem) == 8, "KlyDrawItem layout is shared with shaders");
_Static_assert(sizeof(KlyDrawGroup) == 24, "KlyDrawGroup layout is shared with shaders");

/* Octahedral encoding of a unit vector as snorm16x2. */
uint32_t render_oct_encode(KlyVec3 n);
KlyVec3 render_oct_decode(uint32_t packed);

/* Upper 3x3 inverse transpose (normal matrix) of an affine transform. */
void render_normal_matrix(KlyMat4 m, float out[3][3]);
float render_max_scale(KlyMat4 m);
float render_det3(KlyMat4 m);

/* ---- GPU layouts (shaders/render_common.slang, lighting.slang) ---- */

typedef struct RenderGpuMaterial {
    float base_color[4];
    float roughness, metallic, normal_scale, alpha_cutoff;
    float emissive[3];
    uint32_t flags;
    uint32_t base_tex, normal_tex, mr_tex, emissive_tex;
    uint32_t occlusion_tex;
    float occlusion_strength;
    uint32_t pad[2];
} RenderGpuMaterial;
_Static_assert(sizeof(RenderGpuMaterial) == 80, "material layout is shared with shaders");

typedef struct RenderGpuView {
    float vp[16];           /* jittered view-projection (rasterisation, culling) */
    float planes[6][4];
    float sun_dir[4];
    float sun_color[4];
    float ambient[4];
    float ground[4];        /* ground ambient */
    float view[16];
    float inv_proj[16];
    float unjit_vp[16];
    float prev_vp[16];      /* previous unjittered view-projection, camera motion folded in */
    float screen[4];        /* w, h, 1/w, 1/h */
    float jitter[4];        /* NDC jitter: current xy, previous zw */
    float cluster_z[4];     /* near, far, slices / log(far / near), log(near) * that */
    uint32_t cluster_dims[4]; /* tiles x, y, slices, tile size (px) */
    uint32_t lights[4];     /* light buffer, count, cluster counts, cluster indices */
    uint32_t shadow[4];     /* sun atlas, cascade count, local atlas, local tile buffer */
    float cascade_far[4];
    float cascade_vp[4][16];
    float shadow_params[4]; /* 1/atlas w, 1/atlas h, 1/local atlas size, PCF taps */
    uint32_t misc[4];       /* frame, linear clamp sampler, point clamp sampler, flags */
    float local_params[4];  /* world size of a texel per cascade */
    float sky[4];           /* sky zenith radiance */
    float eye[4];           /* eye position (camera-relative space) */
    float inv_unjit_vp[16];
    float clear[4];         /* the view's clear colour as given (display values) */
} RenderGpuView;
_Static_assert(offsetof(RenderGpuView, ground) == 208, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, screen) == 480, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, cascade_vp) == 592, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, shadow_params) == 848, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, eye) == 912, "view layout is shared with shaders");
_Static_assert(sizeof(RenderGpuView) == 1008, "view layout is shared with shaders");

typedef struct RenderGpuLight {
    float pos_range[4];
    float color[3];
    uint32_t type;
    float dir_cos_outer[4];
    float cos_inner;
    int32_t shadow_tile;
    uint32_t pad[2];
} RenderGpuLight;
_Static_assert(sizeof(RenderGpuLight) == 64, "light layout is shared with shaders");

/* A local shadow atlas tile: view-projection (camera-relative) + uv rect. */
typedef struct RenderGpuShadowTile {
    float vp[16];
    float rect[4];
} RenderGpuShadowTile;
_Static_assert(sizeof(RenderGpuShadowTile) == 80, "tile layout is shared with shaders");

typedef struct DrawPush {
    uint32_t view, vertices, instances, materials, material, sampler;
    float fade;
    uint32_t draw_flags; /* DRAW_* */
    float zone_offset[3];
    uint32_t frame;
} DrawPush;
_Static_assert(sizeof(DrawPush) == 48, "layout shared with shaders/render_common.slang");
enum { DRAW_FADE_COMPLEMENT = 1, DRAW_FLIP = 2 };

typedef struct CullPush {
    uint32_t view, items, clusters, instances, item_groups, groups, commands, counts;
    uint32_t item_count, flags, hiz, hiz_mips;
    float zone_offset[3];
    uint32_t hiz_width, hiz_height;
    uint32_t item_base, group_base, late, phase, hiz_view;
} CullPush;
_Static_assert(sizeof(CullPush) == 88, "layout shared with shaders/cull.slang");

typedef struct PostPush {
    uint32_t src, aux, aux2, sampler, view, flags;
    float p0, p1;
    float src_texel[2], dst_texel[2];
    float p2, p3;
    uint32_t frame, pad;
} PostPush;
_Static_assert(sizeof(PostPush) == 64, "layout shared with shaders/post.slang");

/* ---- Pipelines ---- */

/* Mesh pass kinds; variants by a 5-bit key. */
enum { RP_DEPTH, RP_BASIC, RP_PBR, RP_SHADOW, RP_MASK, RP_COUNT };
enum {
    PK_DOUBLE_SIDED = 1u << 0,
    PK_ALPHA_MASK = 1u << 1,
    PK_BLEND = 1u << 2,
    PK_FLIP = 1u << 3,
    PK_DITHER = 1u << 4,
    PK_COUNT = 32,
};
uint32_t render_pipe_key(uint32_t group_key, bool dither);

#define RENDER_HDR_FORMAT KLY_FORMAT_RGBA16_FLOAT

typedef struct RenderTexture {
    uint64_t guid;
    KlyTexture tex;
    uint32_t bindless;
    uint32_t refs;
} RenderTexture;

struct KlyRenderer {
    KlyRhi *rhi;
    KlyFormat color_format, depth_format;
    KlyPipeline cull, hiz, shift, clusters;
    KlyPipeline mesh[RP_COUNT][PK_COUNT];
    KlyPipeline sky, taa, bloom_down, bloom_up, tonemap, fxaa, outline;
    KlySampler linear;       /* materials: repeat, anisotropic */
    KlySampler linear_clamp; /* post */
    KlySampler point_clamp;  /* shadow gathers */
    KlyRenderSettings settings;
    /* textures */
    KlyVec(RenderTexture) textures;
    KlyMap texture_index; /* guid -> index + 1 */
    KlyVec(uint32_t) free_textures;
    uint32_t texture_live;
    bool warned_bc;
    bool bc_native;
    uint64_t frame; /* views built (dither and grain when there is no history) */
};

struct KlyRenderZone {
    KlyRenderer *r;
    KlyBuffer vertices, indices, clusters, instances, items, item_groups, groups, draws, materials;
    /* draw_count per group: static draws also go through draw-indirect-count,
     * since some drivers (lavapipe) keep the count buffer of an earlier
     * indirect-count draw for a later plain indirect draw */
    KlyBuffer draw_counts;
    uint32_t item_count, group_count, material_count;
    KlyDrawGroup *cpu_groups;
    KlyAabb *group_bounds; /* zone space, per group (transparency sorting) */
    uint32_t *material_flags; /* per material, CPU copy */
    KlyAabb bounds;
    KlyVec(uint64_t) textures; /* adopted references */
};

struct KlyViewHistory {
    uint32_t frames;   /* since reset */
    uint32_t sequence; /* jitter index; keeps counting across resets */
    bool valid;        /* previous matrices are meaningful */
    uint32_t width, height;
    KlyMat4 prev_vp_jit, prev_vp_unjit;
    KlyVec2 prev_jitter_ndc;
    KlyTexture taa[2];
    uint32_t taa_cur;
    bool taa_valid;
    KlyTexture hiz;
    uint32_t hiz_w, hiz_h, hiz_mips;
    bool hiz_valid;
};

KlyPipeline render_mesh_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key);
/* Shadow resolution and filtering per quality level. */
uint32_t render_shadow_resolution(uint32_t quality);
uint32_t render_shadow_taps(uint32_t quality);

/* ---- Lighting (render_light.c) ---- */

/* Near/far planes of a perspective projection (fallbacks otherwise). */
void render_proj_planes(KlyMat4 proj, float *out_near, float *out_far);
/* Adds a sub-pixel NDC offset to a projection. */
KlyMat4 render_jitter_proj(KlyMat4 proj, float jx_ndc, float jy_ndc);
/* Valid lights in order; src[i] = index in `lights` of out[i]. */
uint32_t render_pack_lights(const KlyRenderLight *lights, uint32_t count, RenderGpuLight *out, uint32_t *src);

/* ---- Frame graph pieces (render_frame.c, render_post.c) ---- */

typedef struct RenderPostInput {
    KlyRgTexture hdr, depth;
    KlyRgBuffer view_buf;
    uint32_t width, height;
    KlyViewHistory *history; /* TAA when set */
    bool taa, bloom, fxaa;
    bool clear_background; /* background pixels show the clear colour exactly */
    float exposure;
    uint32_t frame;
    float time_s;
} RenderPostInput;

KlyRgTexture render_add_post(KlyRenderGraph *g, KlyRenderer *r, const RenderPostInput *in);
/* HiZ pyramid of `depth` into `hiz` (a texture with `mips` levels). */
void render_add_hiz_into(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth, KlyRgTexture hiz, uint32_t width,
                         uint32_t height, uint32_t mips);

#endif
