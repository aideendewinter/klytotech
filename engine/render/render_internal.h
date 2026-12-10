/* Render module internals, shared by the files in engine/render only.
 *
 *   render_cook.c      zone batching (CPU)
 *   render_hlod.c      HLOD baking (CPU)
 *   render_atlas.c     HLOD material atlases: charts, packing, baking (CPU)
 *   render_cull.c      CPU culling references, HiZ pyramid
 *   render_renderer.c  renderer, pipelines, settings, zones, view history
 *   render_texture.c   GUID-keyed texture residency, BCn decode
 *   render_light.c     cascades, jitter, light packing (CPU)
 *   render_frame.c     view subgraphs: culling, depth, shadows, lit passes
 *   render_effects.c   ambient occlusion, volumetric fog, auto exposure
 *   render_post.c      TAA, depth of field, motion blur, bloom, tonemapping, FXAA
 *   render_ui.c        game UI pass (batched quads, MSDF text), world-space panels
 *   render_assets.c    cooked models/images -> batches, materials, textures
 *   render_probes.c    light and reflection probes: captures, the probe table */
#ifndef KLY_RENDER_INTERNAL_H
#define KLY_RENDER_INTERNAL_H

#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/thread.h"

#include <stddef.h>

_Static_assert(sizeof(KlyGpuVertex) == 32, "KlyGpuVertex layout is shared with shaders");
_Static_assert(sizeof(KlyGpuCluster) == 64, "KlyGpuCluster layout is shared with shaders");
_Static_assert(sizeof(KlyGpuInstance) == 96, "KlyGpuInstance layout is shared with shaders");
_Static_assert(sizeof(KlyDrawItem) == 8, "KlyDrawItem layout is shared with shaders");
_Static_assert(sizeof(KlyDrawGroup) == 24, "KlyDrawGroup layout is shared with shaders");
_Static_assert(sizeof(KlyGpuMorph) == 16, "KlyGpuMorph layout is shared with shaders");
_Static_assert(sizeof(KlyGpuVertexAttr) == 16, "KlyGpuVertexAttr layout is shared with shaders");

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
    float wrap, toon; /* stylized skin shading (KlyMaterialDesc) */
    uint32_t params;   /* shader-graph parameter block (NONE = defaults) */
    uint32_t samplers; /* the renderer's material sampler table */
    /* the built-in shader's own (pbr.slang; not in the shader-graph
     * contract): the contour's colour multiplier (sRGB-encoded, unorm8 x 3) and the tempera
     * amount (unorm8, top byte), the contour's width in pixels */
    uint32_t contour_tempera;
    float contour_width;
} RenderGpuMaterial;
_Static_assert(sizeof(RenderGpuMaterial) == 96, "material layout is shared with shaders");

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
    uint32_t effects[4];    /* AO texture, exposure buffer, integrated fog buffer, VIEW_FX_* */
    float fog[4];           /* density, height falloff, base height (camera-relative y), anisotropy */
    float fog_albedo[4];    /* rgb, froxel range (m) */
    uint32_t fog_dims[4];   /* froxels x, y, slices, tile size (px) */
    float fog_z[4];         /* near, far, slices / log(far / near), log(near) * that */
    float ao_params[4];     /* radius (m), power, AO texture w, h */
    float shadow_offset[4]; /* xyz: this view's camera in the shared cascades' space */
    float time[4];          /* presentation seconds, the previous frame's (= now without history), frame (as float), temporal AA (1/0) */
    float camera[4];        /* the camera's absolute position, wrapped every RENDER_WORLD_WRAP m */
    /* the previous frame's constants (bindless index + 1, 0 = none): its
     * time, camera (this frame's wrap), eye and view, what velocity passes
     * evaluate last frame's vertex offsets with */
    uint32_t prev[4];
    /* the procedural sky (KlySkyModel, lighting.slang sky_*); sky_zenith.w
     * = 1 with a model, 0 for the plain sky of `sky` and the hemisphere */
    float sky_zenith[4];    /* rgb, model flag */
    float sky_horizon[4];   /* rgb, haze exponent */
    float sky_ground[4];    /* rgb, cos of the sun disc's radius */
    float sky_sun[4];       /* disc radiance rgb, glow sharpness */
    float sky_glow[4];      /* glow rgb, cloud coverage */
    float cloud_lit[4];     /* rgb, cloud scale */
    float cloud_shade[4];   /* rgb, 0 */
    float cloud_offset[4];  /* drift of the cloud noise (wrapped at its period), 0, 0 */
    float sky_sh[9][4];     /* ambient harmonics (rgb; KlySkyModel.sh) */
    float fog_color[4];     /* the fog's ambient in-scattering, rgb */
    /* colour grading (post.slang fs_tonemap); grade_wb.w = 1 when on */
    float grade_wb[4];      /* white balance multipliers rgb, on */
    float grade_lift[4];    /* rgb, saturation */
    float grade_gamma[4];   /* 1 / gamma rgb, contrast */
    float grade_gain[4];    /* rgb, LUT strength */
    uint32_t grade_lut[4];  /* LUT texture (bindless, NONE = none), cells per side, 0, 0 */
    uint32_t probes[4];     /* probe table (bindless, NONE = none; render_probes.c), grids, reflection probes, 0 */
    float probe_origin[4];  /* this view's origin in the table's camera-relative space (KlyRenderProbes.origin), 0 */
    /* celestial skies (KlySkyCelestial: post.slang fs_sky) and more suns
     * (KlyRenderView.suns: lighting.slang) */
    uint32_t celestial[4];  /* bodies buffer (bindless), body count, extra sun count, VIEW_CEL_* */
    float sky_dir[4];       /* the sky's sun xyz (glow, clouds), cloud shadow strength */
    float stars[4];         /* brightness, limit (catalogue) or density (procedural), twinkle, seed */
    float star_rot[3][4];   /* rows of the star frame -> world rotation */
    uint32_t star_grid[4];  /* catalogue buffer (bindless), cells per cube face side, 0, 0 */
    float suns[4][2][4];    /* direction xyz + shadow set (1: the second cascades), radiance rgb */
    uint32_t shadow2[4];    /* the second cascades' atlas, cascade count, 0, 0 */
    float cascade_vp2[4][16];
} RenderGpuView;
#define RENDER_WORLD_WRAP 4096.0
_Static_assert(offsetof(RenderGpuView, ground) == 208, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, screen) == 480, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, cascade_vp) == 592, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, shadow_params) == 848, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, eye) == 912, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, effects) == 1008, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, shadow_offset) == 1104, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, time) == 1120, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, prev) == 1152, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, sky_zenith) == 1168, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, sky_sh) == 1296, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, fog_color) == 1440, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, grade_wb) == 1456, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, probes) == 1536, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, celestial) == 1568, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, star_grid) == 1664, "view layout is shared with shaders");
_Static_assert(offsetof(RenderGpuView, shadow2) == 1808, "view layout is shared with shaders");
_Static_assert(sizeof(RenderGpuView) == 2080, "view layout is shared with shaders");
enum { VIEW_FX_AO = 1, VIEW_FX_FOG = 2, VIEW_FX_SHARED_CASCADES = 4, VIEW_FX_AUTO_EXPOSURE = 8 };
enum { VIEW_CEL_SKY = 1, VIEW_CEL_CATALOGUE = 2, VIEW_CEL_PROCEDURAL = 4 };
/* A sky body in the bodies buffer (post.slang celestial_sky): 12 float4. */
typedef struct RenderGpuSkyBody {
    float v[12][4];
} RenderGpuSkyBody;
#define RENDER_SKY_SHAPE_BYTES ((uint64_t)sizeof(float) * KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H) /* a moon shape after the bodies */
#define RENDER_STAR_GRID 16u /* catalogue cells per cube face side */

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
    /* motion (velocity pass): last frame's instances and vertex positions, NONE = as now */
    uint32_t prev_instances, prev_positions;
    uint32_t depth;    /* velocity pass: the view's depth (visibility test) */
    uint32_t textures; /* residency table of streamed textures (NONE without streaming) */
    uint32_t morph;    /* the zone's KlyGpuMorph buffer (NONE without) */
    float morph_t;     /* KlyViewZone.morph */
    uint32_t attrs;    /* the zone's KlyGpuVertexAttr buffer (NONE: UV set 1 = set 0, white) */
    uint32_t layer;    /* terrain-layer draws: the tile's layer constants (kly/terrain_render.h); NONE otherwise */
    uint32_t placements, placement; /* KlyViewZone.placement: the frame's RenderGpuPlacement[] and this zone's entry (NONE = none) */
} DrawPush;
_Static_assert(sizeof(DrawPush) == 88, "layout shared with shaders/render_common.slang and engine/terrain/terrain_render.c");

/* A placed zone (KlyViewZone.placement), shaders/render_common.slang
 * Placement: rows of the 3x4 transform, rows of its normal matrix (xyz,
 * padded), the clip plane, rows of last frame's transform (motion vectors). */
typedef struct RenderGpuPlacement {
    float rows[3][4];
    float normal[3][4];
    float plane[4];
    float prev_rows[3][4];
} RenderGpuPlacement;
_Static_assert(sizeof(RenderGpuPlacement) == 160, "layout shared with shaders/render_common.slang");
#define RENDER_MAX_PLACEMENTS 1024u
enum { DRAW_FADE_COMPLEMENT = 1, DRAW_FLIP = 2 };

typedef struct CullPush {
    uint32_t view, items, clusters, instances, item_groups, groups, commands, counts;
    uint32_t item_count, flags, hiz, hiz_mips;
    float zone_offset[3];
    uint32_t hiz_width, hiz_height;
    uint32_t item_base, group_base, late, phase, hiz_view;
    uint32_t item_lods, lod_groups; /* mesh LODs (NONE = none) */
    float lod_scale;                /* KlyCullView.lod_scale */
    uint32_t placements, placement; /* KlyViewZone.placement (NONE = none) */
    uint32_t packed, chunks;        /* packing: output commands, per-chunk counts (cs_compact) */
} CullPush;
_Static_assert(sizeof(CullPush) == 116, "layout shared with shaders/cull.slang");
/* Packing works on chunks of this many items of a group (shaders/cull.slang CULL_CHUNK). */
#define RENDER_CULL_CHUNK 256u

typedef struct PostPush {
    uint32_t src, aux, aux2, sampler, view, flags;
    float p0, p1;
    float src_texel[2], dst_texel[2];
    float p2, p3;
    uint32_t frame;
    uint32_t aux3; /* TAA, motion blur: the velocity texture (KLY_BINDLESS_NONE without one) */
} PostPush;
_Static_assert(sizeof(PostPush) == 64, "layout shared with shaders/post.slang");

/* ---- Pipelines ---- */

/* Mesh pass kinds; variants by a 5-bit key. */
enum { RP_DEPTH, RP_BASIC, RP_PBR, RP_SHADOW, RP_MASK, RP_VELOCITY, RP_COUNT };
enum {
    PK_DOUBLE_SIDED = 1u << 0,
    PK_ALPHA_MASK = 1u << 1,
    PK_BLEND = 1u << 2,
    PK_FLIP = 1u << 3,
    PK_DITHER = 1u << 4,
    PK_COUNT = 32,
};
uint32_t render_pipe_key(uint32_t group_key, bool dither);

#define RENDER_HDR_FORMAT KLY_RENDER_HDR_FORMAT
#define RENDER_VELOCITY_FORMAT KLY_FORMAT_RG16_FLOAT
/* Velocity texels no moving zone wrote (camera motion from depth applies). */
#define RENDER_VELOCITY_NONE 60000.0f

/* A streamed texture's mips being copied (and BC-decoded when the device
 * can't sample the format) into a host staging buffer by the renderer's
 * loader thread, so the main thread never touches mip data. */
typedef struct StreamLoad {
    KlyTextureSource source;     /* read only on the loader (thread-safe sources) */
    const uint8_t *owned;
    uint64_t owned_off[16], owned_size[16];
    KlyFormat format, src_format;
    bool decode;
    uint32_t width, height, skip, first, count;
    uint8_t *dst;                /* the mapped staging buffer */
    uint64_t dst_off[16], dst_size[16];
    _Atomic uint32_t state;      /* LOAD_* */
    struct StreamLoad *next;
} StreamLoad;
enum { LOAD_QUEUED, LOAD_RUNNING, LOAD_DONE, LOAD_FAILED };

#define RENDER_MAX_LOADERS 8u

typedef struct RenderTexture {
    uint64_t guid;
    KlyTexture tex;
    uint32_t bindless; /* what materials hold: the image's index, or KLY_TEXTURE_STREAMED | slot */
    uint32_t refs;
    /* streaming (render_texture.c): the image holds mips [resident, mips) */
    bool streamed;
    KlyFormat format, src_format;  /* uploaded / source format (BCn decoded on the CPU when not native) */
    bool decode;
    uint32_t width, height, mips;  /* mip 0 = source mip `skip` (texture quality) */
    uint32_t skip;
    KlyTextureSource source;       /* or owned copies */
    uint8_t *owned;
    uint64_t owned_off[16], owned_size[16];
    uint32_t resident, wanted;
    KlyTexture pending;
    uint32_t pending_mip;
    KlySyncPoint pending_sync;
    KlyBuffer pending_staging;     /* the copy's source, freed when it is published */
    StreamLoad *load;              /* mips being read on the loader thread */
    KlyBuffer load_buf;
    float need, need_next;         /* on-screen size (px): last frame's, this frame's so far */
    float need_floor;              /* kly_renderer_texture_set_need_floor */
} RenderTexture;

typedef struct RenderShiftShader {
    uint64_t name_hash;
    KlyPipeline pipeline, hdr; /* the colour format's, linear views' */
} RenderShiftShader;

/* A shader-graph material shader (render_renderer.c); handle = index + 1. */
typedef struct RenderMatShader {
    uint64_t key;
    uint32_t *spirv; /* NULL = cleared */
    size_t size;
    uint64_t tag;
    uint32_t revision;
    bool failed;     /* a pipeline failed to build: the materials fall back */
    uint32_t flags;  /* KLY_MATERIAL_SHADER_* of the code (animated vertex offsets get motion vectors) */
    char name[64];
    KlyPipeline pipes[RP_COUNT][PK_COUNT];
    KlyPipeline terrain_layer; /* kly_renderer_terrain_layer_pipeline */
    KlyPipeline terrain_offset; /* kly_renderer_terrain_offset_pipeline */
    KlyPipeline foliage;        /* kly_renderer_foliage_pipeline */
    KlyPipeline foliage_depth[2]; /* kly_renderer_foliage_depth_pipeline: depth, shadow */
    KlyPipeline foliage_velocity; /* kly_renderer_foliage_velocity_pipeline */
    KlyPipeline bake;           /* kly_hlod_atlas_bake_gpu */
} RenderMatShader;

struct KlyRenderer {
    KlyRhi *rhi;
    KlyFormat color_format, depth_format;
    KlyPipeline cull, cull_count, cull_compact, hiz, shift, clusters;
    KlyPipeline mesh[RP_COUNT][PK_COUNT];
    KlyPipeline sky, taa, bloom_down, bloom_up, tonemap, fxaa, outline;
    KlyPipeline ao[2], ao_blur, fog_inject, fog_integrate, fog_apply;
    KlyPipeline exposure_histogram, exposure_adapt;
    KlyPipeline dof_prepare, dof_blur, dof_composite, motion_blur;
    KlyPipeline easu, rcas, bilinear; /* upscaling (render_post.c) */
    KlyPipeline temporal;             /* temporal upscaling: accumulation into the RGBA16F history (linear HDR) */
    KlyPipeline expose;               /* KLY_VIEW_LINEAR: the view's exposure on its HDR image */
    KlyPipeline shift_hdr, shift_velocity; /* world-shift composite of linear views, its motion vectors */
    KlyPipeline probe_project, probe_octa, probe_blur; /* light and reflection probe captures (render_probes.c) */
    KlyUpscalerPlugin plugin;
    KlyVec(struct RenderShiftShader) shift_shaders; /* custom composites by name */
    KlyVec(RenderMatShader) mat_shaders; /* shader-graph materials by handle - 1 */
    KlySampler mat_samplers[KLY_MATERIAL_SAMPLER_COUNT]; /* [0] unused: linear repeat is `linear` */
    KlyBuffer sampler_table; /* bindless sampler index per KLY_MATERIAL_SAMPLER_* */
    bool warned_shift;
    KlySampler linear;       /* materials: repeat, anisotropic */
    KlySampler linear_clamp; /* post */
    KlySampler point_clamp;  /* shadow gathers */
    KlyRenderSettings settings;
    /* textures */
    KlyVec(RenderTexture) textures;
    KlyMap texture_index; /* guid -> index + 1 */
    KlyVec(uint32_t) free_textures;
    KlyVec(KlyTexture) luts; /* colour grading LUTs (kly_renderer_lut_create) */
    uint32_t texture_live;
    bool warned_bc;
    bool bc_native;
    /* streaming */
    bool streaming;
    uint64_t texture_budget, upload_budget;
    uint64_t stream_frame;      /* RHI frame index + 1 of the last update */
    KlySyncPoint stream_wait;   /* uploads published so far (graphs wait for them) */
    KlyVec(uint32_t) table;     /* residency table: slot -> image index (NONE = not resident) */
    KlyBuffer table_bufs[KLY_MAX_FRAMES_IN_FLIGHT];
    uint32_t table_cap;
    /* the loader threads (streaming): read mips off the main thread */
    KlyThread loaders[RENDER_MAX_LOADERS];
    uint32_t loader_count, loaders_wanted;
    bool loader_started, loader_quit;
    KlyMutex load_lock;
    KlyCond load_cond;
    StreamLoad *load_head, *load_tail;
    uint64_t frame; /* views built (dither and grain when there is no history) */
    /* async zone uploads (kly_renderer_set_async_uploads) */
    bool async_uploads;
    struct ZoneStaging *collect;          /* while a zone is created: where upload() stages */
    KlyVec(KlyRenderZone *) pending_zones; /* staged, copies not submitted yet */
    /* Parameter blocks made with async uploads, not uploaded yet: the next
     * zone made stages them with its own data (so it draws once they are
     * on the GPU too); a standalone material table stages them with its
     * own, the next frame's flush with nothing else (no CPU wait), a wait
     * uploads them at once. */
    KlyVec(struct PendingParams { KlyBuffer buffer; uint32_t *words; uint32_t count; }) pending_params;
    /* celestial skies (render_celestial.c) */
    KlyBuffer star_grid;     /* the star catalogue binned on a cube (0 = not made) */
    KlyVec(struct RenderSkyShape { uint64_t key; float *radii; }) sky_shapes; /* kly_renderer_sky_shape: NULL radii failed */
    /* Standalone material tables made with async uploads: their bytes
     * (and the parameter blocks waiting then) staged until the next
     * submission of zone uploads (a frame's first view, a wait, a submit,
     * or the first frame that draws it: kly_renderer_material_table_ready
     * submits it and makes the frame's graph wait for it). */
    struct ZoneStaging *table_staged;
    KlyVec(struct TableUpload {
        KlyBuffer table;
        KlySyncPoint sync;    /* value 0 = not submitted yet */
        uint64_t done_frame;  /* RHI frame index + 1 its copy was seen finished (0 = not yet) */
    }) table_uploads;
    KlyVec(struct TableStaging { KlyBuffer buffer; KlySyncPoint sync; }) table_stagings; /* host buffers in flight */
    uint64_t upload_frame;                /* RHI frame index + 1 of the last flush */
    KlySyncPoint upload_last;             /* the last submitted upload (kly_renderer_wait_resident) */
    KlySyncPoint params_sync;             /* this frame's flush of parameter blocks no zone took (0 = none) */
    /* placed zones (KlyViewZone.placement): a host buffer per frame slot */
    KlyBuffer placement_bufs[KLY_MAX_FRAMES_IN_FLIGHT];
    uint64_t placement_frame;             /* RHI frame index + 1 the slot's entries belong to */
    uint32_t placement_used;
};

/* Writes a placement into this frame's buffer: its index (NONE when the
 * frame's buffer is full), and the buffer's bindless index in *buffer. */
uint32_t render_placement_add(KlyRenderer *r, const KlyViewZone *vz, uint32_t *buffer);

typedef KlyVec(uint64_t) RenderU64Vec;

/* A zone's staged uploads: one host buffer, copied by a submission of their own. */
typedef struct ZoneCopy {
    KlyBuffer dst;
    uint64_t src_offset, size;
} ZoneCopy;
typedef struct ZoneStaging {
    KlyVec(uint8_t) bytes;
    KlyVec(ZoneCopy) copies;
} ZoneStaging;

struct KlyRenderZone {
    KlyRenderer *r;
    KlyBuffer vertices, indices, clusters, instances, items, item_groups, groups, draws, materials;
    KlyBuffer item_lods, lod_groups; /* mesh LODs; 0 without */
    KlyBuffer morph; /* world-shift morph targets (KlyGpuMorph per vertex); 0 without */
    KlyBuffer attrs; /* second UV set and colours (KlyGpuVertexAttr per vertex); 0 without */
    /* draw_count per group: static draws also go through draw-indirect-count,
     * since some drivers (lavapipe) keep the count buffer of an earlier
     * indirect-count draw for a later plain indirect draw */
    KlyBuffer draw_counts;
    uint32_t item_count, group_count, material_count;
    uint32_t vertex_count, cluster_count;
    KlyDrawGroup *cpu_groups;
    uint32_t cull_chunks;  /* packing: its largest group in RENDER_CULL_CHUNK chunks */
    KlyAabb *group_bounds; /* zone space, per group (transparency sorting) */
    uint32_t *material_flags; /* per material, CPU copy */
    uint32_t *material_shaders; /* per material: shader-graph shader handle (0 = built-in) */
    uint32_t *material_pipeline; /* per material: the pipeline flags it was cooked with */
    uint64_t *material_keys;     /* per material: caller's key (kly_renderer_zone_set_material_keys), NULL = none */
    KlyMaterialDesc *material_descs; /* per material: what it was created or last updated with */
    KlyBuffer *material_params;  /* per material: an owned parameter block (0 = none) */
    RenderU64Vec *material_textures; /* per material: texture references its parameter block holds */
    KlyVec(KlyBuffer) owned_buffers; /* kly_renderer_zone_adopt_buffer */
    KlyAabb bounds;
    uint64_t hidden_materials; /* kly_renderer_zone_set_materials_hidden: bit m, groups of material m not drawn */
    /* kly_renderer_zone_set_materials_fade: groups of these materials
     * dithered out (fade_out, coverage 1 - materials_fade) and in (fade_in,
     * the complement's pixels) while 0 < materials_fade < 1 */
    uint64_t fade_out_materials, fade_in_materials;
    float materials_fade;
    KlyVec(uint64_t) textures; /* adopted references */
    /* Motion (kly_renderer_zone_set_transforms, _prev_positions): a zone
     * whose instances move keeps CPU copies of this frame's and last
     * frame's instances and writes them into per-frame-slot host buffers
     * (in-flight frames keep reading their own). */
    uint32_t instance_count;
    KlyAabb *instance_bounds; /* per instance, instance space */
    uint64_t *instance_guids; /* per instance (KlyZoneBatch.instance_guids; 0 = merged or none) */
    KlyEntityRange *entity_ranges; /* merged geometry per entity (KlyZoneBatch.entity_ranges) */
    uint32_t entity_range_count;
    /* merged entities hidden (kly_renderer_zone_set_entity_hidden): their
     * vertices' bytes kept here while the zone's are zeroed */
    KlyVec(struct HiddenEntity { uint64_t guid; KlyBuffer stash; }) hidden_entities;
    KlySyncPoint patch_sync;  /* the last such change (graphs wait for it) */
    bool dynamic;
    KlyGpuInstance *cur, *prev;
    uint64_t cur_frame;       /* RHI frame of the last transform change */
    bool moved;               /* prev differs from cur */
    KlyBuffer dyn_instances[KLY_MAX_FRAMES_IN_FLIGHT], dyn_prev[KLY_MAX_FRAMES_IN_FLIGHT];
    uint64_t dyn_rev;         /* bumped whenever cur or prev change */
    uint64_t dyn_written[KLY_MAX_FRAMES_IN_FLIGHT]; /* dyn_rev + 1 each slot holds (0 = none) */
    KlyBuffer prev_positions; /* skinning hook: last frame's vertex positions (float4 per vertex) */
    /* async uploads: staged copies wait for the next frame's flush; the
     * zone draws once its transfer finished (residency) */
    ZoneStaging *staged;
    KlyBuffer staging;         /* the host buffer of a submitted upload, freed once it finished */
    KlySyncPoint upload_sync;  /* 0 = uploaded at creation */
    bool hidden;               /* kly_renderer_zone_set_hidden: views skip it */
};

/* Async zone uploads, once per RHI frame (first view): submits the staged
 * copies (one submission, not waited for), parameter blocks no zone took
 * among them; g (each view's graph) waits for those on the GPU. */
void render_zone_uploads_flush(KlyRenderer *r, KlyRenderGraph *g);
/* Whether a zone's geometry is on the GPU; a zone that just became so
 * makes `g` wait for its transfer (cross-queue visibility). */
bool render_zone_ready(KlyRenderer *r, KlyRenderZone *z, KlyRenderGraph *g);

/* The instance buffer of a zone this frame (its slot buffer when dynamic). */
KlyBuffer render_zone_instances(const KlyRenderZone *z, KlyRhi *rhi);
/* Before a dynamic zone is drawn in a frame: holds still when nothing moved
 * it this frame and fills this slot's buffers. */
void render_zone_motion_sync(KlyRenderZone *z);
/* Last frame's instances (NONE when the zone never moved). */
uint32_t render_zone_prev_instances(const KlyRenderZone *z, KlyRhi *rhi);

struct KlyViewHistory {
    uint32_t frames;   /* since reset */
    uint32_t sequence; /* jitter index; keeps counting across resets */
    bool valid;        /* previous matrices are meaningful */
    uint32_t width, height;
    KlyMat4 prev_vp_jit, prev_vp_unjit;
    KlyVec2 prev_jitter_ndc;
    float prev_time_s; /* presentation time of the previous frame (animated vertex offsets) */
    KlyMat4 prev_view; /* its view matrix and eye (camera-relative): last frame's offsets */
    KlyVec3 prev_eye;
    KlyTexture taa[2];
    uint32_t taa_cur;
    bool taa_valid;
    KlyTexture hiz;
    uint32_t hiz_w, hiz_h, hiz_mips;
    bool hiz_valid;
    KlyTexture up[2];   /* temporal upscaling: full-resolution history (RGBA16F, alpha = accumulated weight) */
    uint32_t up_cur, up_w, up_h;
    bool up_valid;
    KlyBuffer exposure; /* auto exposure state (RenderExposure) */
    bool exposure_valid;
    float exposure_time; /* time_s of the last adaptation */
};

/* Auto exposure state, shared with shaders/effects.slang. */
typedef struct RenderExposure {
    float exposure, average_luminance, target, frames;
} RenderExposure;
#define RENDER_EXPOSURE_BINS 64u

KlyPipeline render_mesh_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key);
/* The pipeline a draw group binds: its material's shader-graph shader when
 * that is available, else the built-in one. */
KlyPipeline render_draw_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key, uint32_t shader);
void render_material_shaders_destroy(KlyRenderer *r);
/* A shader-graph shader whose vertex offset moves with time (drawn into
 * the velocity pass wherever it is used). */
bool render_shader_animated(const KlyRenderer *r, uint32_t handle);
/* Rebuilds shadow variants (depth bias is pipeline state). */
void render_material_shaders_reset_kind(KlyRenderer *r, uint32_t kind);

/* ---- HLOD atlases (render_atlas.c) ---- */

/* Merges a GPU bake's float mip 0 into the atlas (kly_hlod_atlas_bake_gpu). */
/* Uploads the parameter blocks no zone took yet (render_renderer.c). */
void render_params_flush(KlyRenderer *r);
void render_atlas_gpu_merge(KlyHlodAtlas *a, const float *base, const float *normal, const float *orm, const float *emissive);

/* ---- Texture streaming (render_texture.c) ---- */

/* Once per RHI frame (first view): publishes finished uploads, picks
 * residency from last frame's needs and the budget, starts uploads, fills
 * this frame slot's residency table, and makes `g` wait for the uploads. */
void render_stream_update(KlyRenderer *r, KlyRenderGraph *g);
/* A zone was drawn `px` pixels across: its textures need that much. */
void render_stream_need(KlyRenderer *r, const KlyRenderZone *z, float px);
/* This frame's residency table (NONE without streaming). */
uint32_t render_stream_table(const KlyRenderer *r);
/* For a blocking pass that must see whole textures whatever streaming has
 * made resident (the HLOD atlas bake): a residency table of its own in
 * which the streamed textures named by `keys` point at their whole mip
 * chains, read and uploaded now into temporary images. Without streaming
 * NONE (the textures are whole already). End with render_stream_bake_end
 * once the pass has finished on the GPU. */
typedef struct RenderBakeTextures {
    KlyBuffer table;
    KlyVec(KlyTexture) images;
} RenderBakeTextures;
uint32_t render_stream_bake_table(KlyRenderer *r, const uint64_t *keys, uint32_t count, RenderBakeTextures *out);
void render_stream_bake_end(KlyRenderer *r, RenderBakeTextures *bt);
void render_stream_destroy(KlyRenderer *r);
/* Stops the loader thread (after its queued loads). */
void render_stream_loader_stop(KlyRenderer *r);
/* Shadow resolution and filtering per quality level. */
uint32_t render_shadow_resolution(uint32_t quality);
uint32_t render_shadow_taps(uint32_t quality);
/* Constant and slope depth bias of shadow casters per quality level. */
void render_shadow_bias(uint32_t quality, float *constant, float *slope);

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
    bool motion_blur;
    bool clear_background; /* background pixels show the clear colour exactly */
    float exposure;
    uint32_t frame;
    float time_s;
    KlyRenderFocus focus;  /* depth of field when distance > 0 */
    KlyRgTexture velocity; /* moving zones' motion vectors (0 = camera motion only) */
    KlyRgBuffer exposure_buf; /* auto exposure state (0 = fixed exposure) */
    float adapt_dt;        /* seconds to adapt over; < 0 = snap to the target */
    bool no_metering;      /* exposure_buf is read only: another view's, or metered later */
    bool linear;           /* KLY_VIEW_LINEAR: stop after the exposure (exposed linear HDR out) */
} RenderPostInput;

KlyRgTexture render_add_post(KlyRenderGraph *g, KlyRenderer *r, const RenderPostInput *in);

/* Bloom, exposure, tonemapping and grading (the view's constants) and
 * FXAA: an HDR image to the colour format at its own size. */
typedef struct RenderFinish {
    KlyRgBuffer view_buf;
    bool bloom, fxaa, sharpen;
    KlyRgTexture clear_depth; /* the background shows the clear colour (0 = no) */
    float exposure;
    KlyRgBuffer exposure_buf; /* auto exposure (0 = none) */
    uint32_t frame;
} RenderFinish;
KlyRgTexture render_add_finish(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture hdr, const RenderFinish *in);

/* ---- Effects (render_effects.c) ---- */

/* Half-resolution ambient occlusion of `depth` into `ao` (a texture from
 * render_ao_texture; RG16F: visibility, view depth). */
KlyRgTexture render_ao_texture(KlyRenderGraph *g, uint32_t width, uint32_t height);
void render_add_ao(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth, KlyRgBuffer view_buf, uint32_t width,
                   uint32_t height, uint32_t mode, uint32_t frame, KlyRgTexture ao);

typedef struct RenderFogInput {
    KlyRgBuffer view_buf, lights, cluster_counts, cluster_indices, tiles;
    KlyRgTexture sun_atlas, local_atlas;
    uint32_t dims[3];
    uint32_t frame;
} RenderFogInput;
/* Froxel scattering and its front-to-back integral into `integral` (from
 * render_fog_buffer: float4 per froxel). */
KlyRgBuffer render_fog_buffer(KlyRenderGraph *g, const uint32_t dims[3]);
void render_add_fog(KlyRenderGraph *g, KlyRenderer *r, const RenderFogInput *in, KlyRgBuffer integral);
void render_add_fog_apply(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture hdr, KlyRgTexture depth, KlyRgBuffer view_buf,
                          KlyRgBuffer fog);
/* Histogram of `hdr` and the adapted exposure into `state` (RenderExposure);
 * `depth` (0 = none) weights the pixels: the sky barely, the centre most.
 * `exposed`: hdr was multiplied by state's exposure already. */
void render_add_exposure(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture hdr, KlyRgTexture depth, uint32_t width,
                         uint32_t height, KlyRgBuffer state, float dt, bool exposed);
/* Froxel grid of a view for a fog quality (1 low, 2 high). */
void render_fog_dims(uint32_t quality, uint32_t width, uint32_t height, uint32_t dims[4]);
bool render_effects_create(KlyRenderer *r);
void render_effects_destroy(KlyRenderer *r);
/* The star catalogue's grid buffer (bindless; made at first use, NONE
 * when it can't be) and the celestial resources' teardown. */
uint32_t render_star_grid(KlyRenderer *r);
const float *render_sky_shape_radii(const KlyRenderer *r, uint32_t handle); /* NULL: no such shape */
void render_celestial_destroy(KlyRenderer *r);
/* HiZ pyramid of `depth` into `hiz` (a texture with `mips` levels). */
void render_add_hiz_into(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth, KlyRgTexture hiz, uint32_t width,
                         uint32_t height, uint32_t mips);

#endif
