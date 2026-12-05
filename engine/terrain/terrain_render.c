/* Terrain drawing (see kly/terrain_render.h): GPU tiles kept in sync with
 * chunk, splat and hole revisions, shared stitched index lists per
 * (lod, edge mask), CPU frustum culling per chunk, the splat pass and
 * instanced foliage, plus the depth, shadow-cascade, renderer-lit and
 * motion-vector variants the renderer's view hook uses.
 *
 * Foliage: the built-in shapes are procedural plants (kly/procgen.h), a
 * few variants with levels of detail each, in one vertex and index buffer;
 * the painterly textures (cards, bark, stone, the layer styles) are made
 * once per renderer. A zone's instances of a type are sorted by variant
 * and then into 16 m buckets ("runs" with bounds), so each frame culls
 * runs, picks the levels whose distance bands they reach and draws
 * consecutive runs of one (variant, level) in one instanced draw; the
 * vertex shader keeps each instance in its band and the fragment shader
 * cross-fades neighbouring levels. */
#include "terrain_internal.h"

#include "kly/render_graph.h"
#include "kly/rhi.h"
#include "kly/terrain_render.h"

#include <stdlib.h>

#define MAX_LODS 11u
/* Foliage material draws: alpha as coverage (material_entries.slang foliage_cut). */
#define FOLIAGE_COVERAGE 32u
/* Foliage runs: instances bucketed by 16 m squares of their zone. */
#define FOLIAGE_BUCKET 16.0f
/* Built-in textures: cards and tiles, ground styles (with normal maps). */
#define FOLIAGE_TEX_SIZE TERRAIN_FOLIAGE_TEX_SIZE
#define GROUND_TEX_SIZE 256u
#define TEX_SEED TERRAIN_TEX_SEED
/* Mesh slots of a foliage type drawn from a model (KlyFoliageMesh). */
#define MESH_SLOTS KLY_FOLIAGE_MESH_SLOTS
#define SLOT_MESH 16u

/* A foliage vertex on the GPU (shaders/terrain.slang load_fvert):
 * position, octahedral normal, uv as two halves, slot | wind weight << 8 |
 * occlusion << 16 | flags << 24. */
typedef struct FoliageVertexGpu {
    float pos[3];
    uint32_t normal, uv, attrs;
} FoliageVertexGpu;
_Static_assert(sizeof(FoliageVertexGpu) == 24, "layout shared with shaders/terrain.slang and material_entries.slang");

typedef struct ShapeRange {
    uint32_t first, count;
    int32_t base;
} ShapeRange;

typedef struct GpuTile {
    const KlyTerrain *terrain;
    uint64_t uid;
    KlyTerrainColumn col;
    KlyBuffer vb;
    KlyTexture splat[2], holes;
    uint32_t chunks, cq;
    uint32_t *chunk_rev;      /* uploaded revision per chunk */
    float *chunk_lo, *chunk_hi;
    uint32_t splat_rev, holes_rev;
    KlyBuffer layer_consts;   /* TerrainLayerGpu: what shader-graph layers read */
    uint32_t vertex_count;    /* chunk grids in vb */
    uint32_t off_base;        /* first vertex in the renderer's offsets buffer (this frame) */
    uint32_t off_gen;         /* the terrain's static offsets its heights include */
    bool used;
} GpuTile;

/* A tile's constants for shader-graph layers (the material contract's
 * fs_terrain_layer, shaders/material_entries.slang). */
typedef struct TerrainLayerGpu {
    uint32_t splat0, splat1, holes, sampler;
    uint32_t res, layers;
    float tile[2];
} TerrainLayerGpu;
_Static_assert(sizeof(TerrainLayerGpu) == 32, "layout shared with shaders/material_entries.slang");

/* The renderer's per-draw push constants (DrawPush in engine/render/
 * render_internal.h, shaders/render_common.slang): the material contract's
 * terrain-layer entry points read them. */
typedef struct MaterialPush {
    uint32_t view, vertices, instances, materials, material, sampler;
    float fade;
    uint32_t draw_flags; /* layer << 8 */
    float zone_offset[3];
    uint32_t frame;
    uint32_t prev_instances, prev_positions, depth, textures, morph;
    float morph_t;
    uint32_t attrs, layer;
    uint32_t placements, placement;
} MaterialPush;
_Static_assert(sizeof(MaterialPush) == 88, "layout shared with shaders/render_common.slang DrawPush");

typedef struct IndexSet {
    uint32_t cq, lods;
    uint32_t first[MAX_LODS][16], count[MAX_LODS][16];
    KlyBuffer ib;
} IndexSet;

/* Consecutive instances of one (type, variant) in one bucket: their
 * positions' bounds (zone-local). */
typedef struct FoliageRun {
    uint32_t first, count;
    float lo[3], hi[3];
} FoliageRun;

typedef struct FoliageZoneGpu {
    KlyBuffer inst;
    KlyDVec3 origin;
    /* runs of (type f, variant v): run_at[f * VARIANTS + v] .. [+ 1] */
    uint32_t run_at[KLY_TERRAIN_MAX_FOLIAGE * KLY_FOLIAGE_VARIANTS + 1];
    KlyVec(FoliageRun) runs;
} FoliageZoneGpu;

typedef struct FoliageSet {
    const KlyTerrain *terrain;
    uint32_t rev;
    uint64_t types_key;       /* the foliage types the runs were made for (variants depend on mesh or shape) */
    KlyVec(FoliageZoneGpu) zones;
} FoliageSet;

/* A foliage type drawn from a model (kly_terrain_renderer_set_foliage_mesh). */
typedef struct MeshFoliage {
    const KlyTerrain *terrain;
    uint32_t type;
    uint64_t key;
    KlyBuffer vb, ib;
    uint32_t lods, variants;  /* levels: the most any variant has (fewer repeat their last) */
    ShapeRange lod[KLY_FOLIAGE_VARIANTS][KLY_FOLIAGE_LODS];
    float reach, top, bottom;
    KlyBuffer slots;          /* MeshSlotGpu[MESH_SLOTS] (terrain.slang foliage_albedo) */
} MeshFoliage;

/* A model's material slot on the GPU (shaders/terrain.slang MeshSlot). */
typedef struct MeshSlotGpu {
    float color[4];
    uint32_t tex[4];          /* base colour, normal map, metal-roughness, emission */
    float roughness, metallic, normal_scale;
    uint32_t flags;           /* KLY_FOLIAGE_SLOT_PBR */
    float emissive[4];
} MeshSlotGpu;
_Static_assert(sizeof(MeshSlotGpu) == 64, "layout shared with shaders/terrain.slang");

/* One recorded draw: terrain chunk or foliage instances. */
typedef struct OffsetCache {
    KlyBuffer buf;
    uint64_t cap;               /* vertices */
    uint64_t frame;             /* RHI frame index + 1 the offsets are of (0 = none) */
    const KlyTerrain *terrain;
    const KlyRenderGraph *graph;
    KlyRgBuffer rg;
} OffsetCache;

typedef struct DrawCmd {
    bool foliage;
    KlyBuffer ib;
    uint32_t first_index, index_count;
    int32_t vertex_offset;
    uint32_t first_instance, instance_count;
    uint32_t push[24];
    uint32_t layer_consts;    /* terrain chunks: the tile's TerrainLayerGpu (bindless) */
} DrawCmd;
typedef KlyVec(DrawCmd) DrawVec;

struct KlyTerrainRenderer {
    KlyRhi *rhi;
    KlyPipeline terrain, foliage;             /* plain sun and ambient */
    KlyPipeline terrain_lit, foliage_lit;     /* the renderer's lighting */
    KlyPipeline terrain_depth, foliage_depth; /* depth pre-pass */
    KlyPipeline terrain_shadow, foliage_shadow; /* shadow cascades (bias as fixed state) */
    float shadow_bias[2];
    KlyFormat depth_format;
    KlySampler clamp;
    KlyVec(GpuTile) tiles;
    KlyVec(IndexSet) index_sets;
    KlyBuffer shape_vb, shape_ib;
    ShapeRange shape[KLY_FOLIAGE_SHAPE_COUNT][KLY_FOLIAGE_VARIANTS][KLY_FOLIAGE_LODS];
    uint32_t shape_lods[KLY_FOLIAGE_SHAPE_COUNT];
    float shape_reach[KLY_FOLIAGE_SHAPE_COUNT], shape_top[KLY_FOLIAGE_SHAPE_COUNT], shape_bottom[KLY_FOLIAGE_SHAPE_COUNT];
    KlyVec(FoliageSet) foliage_sets;
    KlyVec(MeshFoliage) meshes;
    /* painterly textures: per KlyProcTexture, normal maps of those with one */
    KlyTexture tex[KLY_PROC_TEX_COUNT], nrm[KLY_PROC_TEX_COUNT];
    KlySampler wrap;
    KlyPipeline foliage_velocity; /* motion vectors of swaying built-in foliage (made on first use) */
    double gen_ms;                /* generating the shapes and textures at creation (wall clock) */
    uint64_t frame;
    KlyVec(DrawVec *) lists;  /* this frame's draw lists (graph passes point into them) */
    KlyTerrainRenderStats stats;
    KlyPipeline terrain_lit_blend; /* the renderer's lighting over blended material-layer surfaces */
    /* vertex offsets of material layers: every tile's vertices in one
     * buffer (float4 each), rebuilt once per frame by the first call that
     * lists offset layers; the graph tracks it through an import. [1]:
     * the same layers with the previous frame's inputs (motion vectors). */
    OffsetCache off[2];
    KlyPipeline terrain_velocity; /* motion vectors of animated offsets (made on first use) */
};

/* Push constants (shaders/terrain.slang TerrainPush / FoliagePush). */
typedef struct TerrainPush {
    uint32_t view, vertices, splat0, splat1, holes, sampler, materials, res, layers, light_view;
    uint32_t offsets, off_base; /* the material layers' vertex offsets (NONE = none), the tile's first vertex in them */
    float offset[3];
    uint32_t surface_share; /* fs_terrain_lit_blend: the toon share target */
    float tile_size[2], noise_origin[2];
    uint32_t surface[4]; /* fs_terrain_lit_blend: the material layers' surface targets */
} TerrainPush;
_Static_assert(sizeof(TerrainPush) == 96, "layout shared with shaders/terrain.slang");

typedef struct FoliagePush {
    uint32_t view, vertices, instances, materials, type, light_view;
    float skip; /* fraction of instances not drawn */
    uint32_t lod;
    float offset[3];
    uint32_t frame;
    float origin[2]; /* zone origin xz, wrapped every 4096 m */
    uint32_t depth;
    uint32_t textures; /* the renderer's residency table: models' streamed textures resolve through it */
} FoliagePush;
_Static_assert(sizeof(FoliagePush) == 64, "layout shared with shaders/terrain.slang");

typedef struct ViewData {
    float vp[16];
    float sun_dir[4], sun_color[4], ambient[4]; /* ambient w: presentation seconds */
} ViewData;
_Static_assert(sizeof(ViewData) == 112, "layout shared with shaders/terrain.slang");

/* Per foliage type (shaders/terrain.slang load_ftype; material_entries.slang
 * foliage_band reads lod at 304 + type * 128 + 32). */
typedef struct FoliageTypeGpu {
    float color[4];     /* rgb, size */
    float stem[4];      /* rgb, wind weight */
    float lod[4];       /* level 1 start, level 2 start, far distance, levels */
    uint32_t mesh_slots;       /* a model's MeshSlotGpu buffer (bindless), NONE = none */
    uint32_t pad[19];
} FoliageTypeGpu;
_Static_assert(sizeof(FoliageTypeGpu) == 128, "layout shared with shaders/terrain.slang");

typedef struct Materials {
    float layer_color[KLY_TERRAIN_MAX_LAYERS][4];
    float detail[KLY_TERRAIN_MAX_LAYERS];
    uint32_t layer_style[KLY_TERRAIN_MAX_LAYERS];
    uint32_t style_tex[8];          /* albedo, normal map of styles 1..4 */
    uint32_t slot_tex[16];          /* per KlyProcSlot; [15] = the wrap sampler */
    float wind[4];                  /* direction x, z, strength */
    FoliageTypeGpu types[KLY_TERRAIN_MAX_FOLIAGE];
} Materials;
_Static_assert(sizeof(Materials) == 2352, "layout shared with shaders/terrain.slang");
_Static_assert(offsetof(Materials, types) == 304, "layout shared with shaders/terrain.slang and material_entries.slang");

/* (shaders/terrain.slang, material_entries.slang foliage_vertex: crowd and
 * age shape tree crowns, kly_foliage_crowding) */
typedef struct FoliageGpuInstance {
    float pos[3], yaw, scale, rnd, crowd, age;
} FoliageGpuInstance;

/* ---- create / destroy ---- */

/* Half float, rounded to nearest (uvs). */
static uint16_t half_of(float f) {
    uint32_t x;
    memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u, m = x & 0x7fffffu;
    int32_t e = (int32_t)((x >> 23) & 0xffu) - 127 + 15;
    if (e >= 31) return (uint16_t)(sign | 0x7c00u);
    if (e <= 0) {
        if (e < -10) return (uint16_t)sign;
        m |= 0x800000u;
        uint32_t sh = (uint32_t)(14 - e), h = m >> sh;
        if ((m >> (sh - 1)) & 1u) h++;
        return (uint16_t)(sign | h);
    }
    uint32_t h = sign | ((uint32_t)e << 10) | (m >> 13);
    if (m & 0x1000u) h++;
    return (uint16_t)h;
}

static FoliageVertexGpu foliage_vertex(KlyVec3 p, KlyVec3 n, KlyVec2 uv, uint32_t slot, uint32_t bend, uint32_t ao, uint32_t flags) {
    return (FoliageVertexGpu){ { p.x, p.y, p.z }, kly_terrain_oct_encode(n), (uint32_t)half_of(uv.x) | (uint32_t)half_of(uv.y) << 16,
                               slot | bend << 8 | ao << 16 | flags << 24 };
}

typedef KlyVec(FoliageVertexGpu) FoliageVertexVec;
typedef KlyVec(uint32_t) U32Vec;

/* ---- generated content: shapes and painterly textures ----
 * Pure functions of their indices, generated on a few threads (each item
 * into its own slot) and uploaded in index order: the same bytes whatever
 * the thread count. */
typedef struct GenItem {
    uint32_t kind;            /* 0 = a shape level, 1 = a texture */
    uint32_t a, b, c;         /* shape, variant, level / texture, normal map, size */
    KlyProcMesh mesh;
    KlyProcImage image;
    bool ok;
} GenItem;

typedef struct GenWork {
    GenItem *items;
    uint32_t count;
    _Atomic uint32_t next;
} GenWork;

static void gen_item(GenItem *it) {
    if (it->kind == 0) {
        uint32_t seed;
        float age;
        terrain_variant_plant(it->a, it->b, &seed, &age);
        kly_procgen_plant_aged(terrain_shape_plant(it->a), seed, age, it->c, &it->mesh);
        it->ok = true;
    } else {
        it->ok = kly_procgen_texture((KlyProcTexture)it->a, it->c, TEX_SEED + it->a, it->b == 1, NULL, &it->image);
    }
}

static void gen_worker(void *arg) {
    GenWork *w = arg;
    for (;;) {
        uint32_t i = atomic_fetch_add(&w->next, 1u);
        if (i >= w->count) return;
        gen_item(&w->items[i]);
    }
}

/* Runs every item, on up to four threads besides the caller's. */
static void gen_run(GenWork *w) {
    uint32_t extra = KLY_MIN(kly_cpu_count() > 1 ? kly_cpu_count() - 1 : 0u, 4u);
    KlyThread th[4];
    bool started[4] = { false };
    for (uint32_t i = 0; i < extra; ++i) started[i] = kly_thread_start(&th[i], "terrain gen", gen_worker, w, KLY_THREAD_PRIORITY_NORMAL);
    gen_worker(w);
    for (uint32_t i = 0; i < extra; ++i)
        if (started[i]) kly_thread_join(&th[i]);
}

static void build_shapes(KlyTerrainRenderer *r, GenItem *items, uint32_t count) {
    FoliageVertexVec verts = { 0 };
    U32Vec idx = { 0 };
    for (uint32_t s = 0; s < KLY_FOLIAGE_SHAPE_COUNT; ++s) {
        float reach = 0, top = 0, bottom = 0;
        for (uint32_t k = 0; k < count; ++k) {
            GenItem *it = &items[k];
            if (it->kind != 0 || it->a != s) continue;
            KlyProcMesh *m = &it->mesh;
            r->shape[s][it->b][it->c] = (ShapeRange){ idx.len, m->indices.len, (int32_t)verts.len };
            kly_vec_foreach(KlyProcVertex, pv, &m->verts) {
                kly_vec_push(&verts, foliage_vertex(pv->pos, pv->normal, pv->uv, pv->slot, pv->bend, pv->ao, pv->flags));
                reach = KLY_MAX(reach, sqrtf(pv->pos.x * pv->pos.x + pv->pos.z * pv->pos.z));
                top = KLY_MAX(top, pv->pos.y);
                bottom = KLY_MIN(bottom, pv->pos.y);
            }
            kly_vec_foreach(uint32_t, i, &m->indices) kly_vec_push(&idx, *i);
            kly_procgen_mesh_free(m);
        }
        r->shape_reach[s] = reach;
        r->shape_top[s] = top;
        r->shape_bottom[s] = bottom;
    }
    r->shape_vb = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)verts.len * sizeof(FoliageVertexGpu), .usage = KLY_BUFFER_STORAGE, .name = "foliage shapes" });
    r->shape_ib = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)idx.len * 4, .usage = KLY_BUFFER_INDEX, .name = "foliage shape indices" });
    kly_rhi_upload_buffer_now(r->rhi, r->shape_vb, 0, verts.data, (uint64_t)verts.len * sizeof(FoliageVertexGpu));
    kly_rhi_upload_buffer_now(r->rhi, r->shape_ib, 0, idx.data, (uint64_t)idx.len * 4);
    kly_vec_free(&verts);
    kly_vec_free(&idx);
}

static KlyTexture upload_image(KlyRhi *rhi, const KlyProcImage *im, const char *name) {
    KlyTexture t = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = im->width, .height = im->height,
                                                                   .mip_levels = im->mip_count,
                                                                   .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = name });
    if (!t.id) return t;
    const void *data[KLY_PROCGEN_MAX_MIPS];
    uint64_t sizes[KLY_PROCGEN_MAX_MIPS];
    for (uint32_t l = 0; l < im->mip_count; ++l) {
        data[l] = im->pixels + im->offset[l];
        sizes[l] = (uint64_t)KLY_MAX(im->width >> l, 1u) * KLY_MAX(im->height >> l, 1u) * 4;
    }
    kly_rhi_upload_texture_mips_now(rhi, t, data, sizes, im->mip_count, KLY_RHI_ACCESS_SHADER_READ);
    return t;
}

/* The painterly textures: foliage cards and tiles, the layer styles with
 * their normal maps (generated once per renderer: deterministic). */
static bool build_textures(KlyTerrainRenderer *r, GenItem *items, uint32_t count) {
    bool ok = true;
    for (uint32_t k = 0; k < count; ++k) {
        GenItem *it = &items[k];
        if (it->kind != 1 || !it->ok) continue;
        KlyTexture *dst = it->b ? &r->nrm[it->a] : &r->tex[it->a];
        if (ok) *dst = upload_image(r->rhi, &it->image, it->b ? "terrain normal map" : "terrain painterly texture");
        kly_procgen_image_free(&it->image);
        ok = ok && dst->id;
    }
    if (!ok) return false;
    r->wrap = kly_rhi_sampler_create(r->rhi, &(KlySamplerDesc){ .max_anisotropy = 8.0f, .name = "terrain textures" });
    return r->wrap.id != 0;
}

KlyTerrainRenderer *kly_terrain_renderer_create(KlyRhi *rhi, KlyFormat color_format, KlyFormat depth_format) {
    KlyTerrainRenderer *r = KLY_NEW(KlyTerrainRenderer);
    r->rhi = rhi;
    color_format = color_format ? color_format : KLY_FORMAT_RGBA8_UNORM;
    depth_format = depth_format ? depth_format : KLY_FORMAT_D32_FLOAT;
    r->terrain = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_terrain"), .fs = kly_shader_embedded("terrain.fs_terrain"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1,
        .color_formats = { color_format }, .depth_format = depth_format, .name = "terrain" });
    /* Foliage shapes carry every face they show: closed shapes, and thin cards
     * with a triangle per side (kly_foliage_shape_mesh). Colour passes cull
     * back faces, or a card's far-side triangle (same depth, its normal
     * flipped by the shaders' two-sided lighting) would cover the near side.
     * The depth pre-pass culls them too: the far-side triangle's depth can
     * come out a hair nearer than the near side's (the same plane set up
     * from another vertex order), and the colour pass, testing against it,
     * would leave a lattice of unshaded pixels on the card. Shadows draw
     * both. */
    r->foliage = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_foliage"), .fs = kly_shader_embedded("terrain.fs_foliage"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1,
        .color_formats = { color_format }, .depth_format = depth_format, .name = "foliage" });
    r->terrain_lit = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_terrain"), .fs = kly_shader_embedded("terrain.fs_terrain_lit"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1,
        .color_formats = { color_format }, .depth_format = depth_format, .name = "terrain lit" });
    r->foliage_lit = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_foliage"), .fs = kly_shader_embedded("terrain.fs_foliage_lit"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1,
        .color_formats = { color_format }, .depth_format = depth_format, .name = "foliage lit" });
    r->terrain_lit_blend = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_terrain"), .fs = kly_shader_embedded("terrain.fs_terrain_lit_blend"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1,
        .color_formats = { color_format }, .depth_format = depth_format, .name = "terrain lit (blended layers)" });
    r->terrain_depth = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_terrain"), .fs = kly_shader_embedded("terrain.fs_terrain_depth"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS, .depth_write = true, .depth_format = depth_format,
        .name = "terrain depth" });
    r->foliage_depth = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_foliage"), .fs = kly_shader_embedded("terrain.fs_foliage_depth"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS, .depth_write = true, .depth_format = depth_format,
        .name = "foliage depth" });
    r->depth_format = depth_format;
    r->clamp = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){ .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP,
                                                               .address_w = KLY_ADDRESS_CLAMP, .name = "terrain splat" });
    if (!r->terrain.id || !r->foliage.id || !r->terrain_lit.id || !r->foliage_lit.id || !r->terrain_depth.id ||
        !r->foliage_depth.id || !r->terrain_lit_blend.id || !r->clamp.id) {
        kly_log_error("terrain: pipelines failed");
        kly_terrain_renderer_destroy(r);
        return NULL;
    }
    /* the shapes' levels and the textures, generated together */
    GenWork w = { 0 };
    uint32_t cap = KLY_PROC_TEX_COUNT * 2;
    for (uint32_t sh = 0; sh < KLY_FOLIAGE_SHAPE_COUNT; ++sh) {
        r->shape_lods[sh] = KLY_MIN(kly_procgen_plant_lods(terrain_shape_plant(sh)), KLY_FOLIAGE_LODS);
        cap += kly_foliage_shape_variants((KlyFoliageShape)sh) * r->shape_lods[sh];
    }
    w.items = KLY_NEW_ARRAY(GenItem, cap);
    memset(w.items, 0, sizeof(GenItem) * cap);
    /* textures first: the slowest items start first */
    for (uint32_t t = 0; t < KLY_PROC_TEX_COUNT; ++t)
        for (uint32_t nm = 0; nm < 2; ++nm)
            w.items[w.count++] = (GenItem){ .kind = 1, .a = t, .b = nm,
                                            .c = t >= KLY_PROC_TEX_GROUND_GRASS && t <= KLY_PROC_TEX_GROUND_SAND ? GROUND_TEX_SIZE
                                                                                                                 : FOLIAGE_TEX_SIZE };
    for (uint32_t sh = 0; sh < KLY_FOLIAGE_SHAPE_COUNT; ++sh)
        for (uint32_t v = 0; v < kly_foliage_shape_variants((KlyFoliageShape)sh); ++v)
            for (uint32_t l = 0; l < r->shape_lods[sh]; ++l) w.items[w.count++] = (GenItem){ .kind = 0, .a = sh, .b = v, .c = l };
    atomic_init(&w.next, 0u);
    uint64_t t0 = kly_time_ns(); // determinism: a timing for statistics only
    gen_run(&w);
    r->gen_ms = (double)(kly_time_ns() - t0) * 1e-6; // determinism: statistics only
    build_shapes(r, w.items, w.count);
    bool tex_ok = build_textures(r, w.items, w.count);
    kly_free(w.items);
    if (!tex_ok) {
        kly_log_error("terrain: textures failed");
        kly_terrain_renderer_destroy(r);
        return NULL;
    }
    return r;
}

static void tile_gpu_free(KlyTerrainRenderer *r, GpuTile *g) {
    kly_rhi_buffer_destroy(r->rhi, g->vb);
    for (int i = 0; i < 2; ++i)
        if (g->splat[i].id) kly_rhi_texture_destroy(r->rhi, g->splat[i]);
    if (g->holes.id) kly_rhi_texture_destroy(r->rhi, g->holes);
    kly_rhi_buffer_destroy(r->rhi, g->layer_consts);
    kly_free(g->chunk_rev);
    kly_free(g->chunk_lo);
    kly_free(g->chunk_hi);
}

static void foliage_set_clear(KlyTerrainRenderer *r, FoliageSet *fs) {
    kly_vec_foreach(FoliageZoneGpu, z, &fs->zones) {
        kly_rhi_buffer_destroy(r->rhi, z->inst);
        kly_vec_free(&z->runs);
    }
    kly_vec_clear(&fs->zones);
}

static void mesh_foliage_free(KlyTerrainRenderer *r, MeshFoliage *m) {
    if (m->vb.id) kly_rhi_buffer_destroy(r->rhi, m->vb);
    if (m->ib.id) kly_rhi_buffer_destroy(r->rhi, m->ib);
    if (m->slots.id) kly_rhi_buffer_destroy(r->rhi, m->slots);
}

/* The slots' buffer (made again on a material change: the old one is
 * destroyed after the frames drawing it). */
static void mesh_slots_set(KlyTerrainRenderer *r, MeshFoliage *mf, const KlyFoliageMesh *m) {
    if (mf->slots.id) kly_rhi_buffer_destroy(r->rhi, mf->slots);
    MeshSlotGpu g[MESH_SLOTS];
    memset(g, 0, sizeof g);
    for (uint32_t k = 0; k < MESH_SLOTS; ++k) {
        const KlyFoliageMeshSlot *sl = k < m->slot_count ? &m->slots[k] : NULL;
        KlyVec4 c = sl ? sl->color : kly_v4(1, 1, 1, 0);
        memcpy(g[k].color, &c, sizeof c);
        bool pbr = sl && (sl->flags & KLY_FOLIAGE_SLOT_PBR);
        g[k].tex[0] = sl ? sl->texture : KLY_BINDLESS_NONE;
        g[k].tex[1] = pbr ? sl->normal_texture : KLY_BINDLESS_NONE;
        g[k].tex[2] = pbr ? sl->metal_rough_texture : KLY_BINDLESS_NONE;
        g[k].tex[3] = pbr ? sl->emissive_texture : KLY_BINDLESS_NONE;
        g[k].roughness = pbr ? sl->roughness : 0.7f;
        g[k].metallic = pbr ? sl->metallic : 0.0f;
        g[k].normal_scale = pbr ? sl->normal_scale : 1.0f;
        g[k].flags = pbr ? KLY_FOLIAGE_SLOT_PBR : 0u;
        if (pbr) memcpy(g[k].emissive, &sl->emissive, sizeof sl->emissive);
    }
    mf->slots = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = sizeof g, .usage = KLY_BUFFER_STORAGE, .name = "foliage mesh slots" });
    if (mf->slots.id) kly_rhi_upload_buffer_now(r->rhi, mf->slots, 0, g, sizeof g);
}

static void free_lists(KlyTerrainRenderer *r) {
    kly_vec_foreach(DrawVec *, l, &r->lists) {
        kly_vec_free(*l);
        kly_free(*l);
    }
    kly_vec_clear(&r->lists);
}

void kly_terrain_renderer_release(KlyTerrainRenderer *r, const KlyTerrain *t) {
    if (!r) return;
    for (uint32_t i = 0; i < r->tiles.len;) {
        if (r->tiles.data[i].terrain == t) {
            tile_gpu_free(r, &r->tiles.data[i]);
            kly_vec_swap_remove(&r->tiles, i);
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < r->foliage_sets.len;) {
        if (r->foliage_sets.data[i].terrain == t) {
            foliage_set_clear(r, &r->foliage_sets.data[i]);
            kly_vec_free(&r->foliage_sets.data[i].zones);
            kly_vec_swap_remove(&r->foliage_sets, i);
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < r->meshes.len;) {
        if (r->meshes.data[i].terrain == t) {
            mesh_foliage_free(r, &r->meshes.data[i]);
            kly_vec_swap_remove(&r->meshes, i);
        } else {
            i++;
        }
    }
}

void kly_terrain_renderer_destroy(KlyTerrainRenderer *r) {
    if (!r) return;
    kly_vec_foreach(GpuTile, g, &r->tiles) tile_gpu_free(r, g);
    kly_vec_free(&r->tiles);
    kly_vec_foreach(IndexSet, s, &r->index_sets) kly_rhi_buffer_destroy(r->rhi, s->ib);
    kly_vec_free(&r->index_sets);
    kly_vec_foreach(FoliageSet, fs, &r->foliage_sets) {
        foliage_set_clear(r, fs);
        kly_vec_free(&fs->zones);
    }
    kly_vec_free(&r->foliage_sets);
    kly_vec_foreach(MeshFoliage, m, &r->meshes) mesh_foliage_free(r, m);
    kly_vec_free(&r->meshes);
    for (uint32_t t = 0; t < KLY_PROC_TEX_COUNT; ++t) {
        if (r->tex[t].id) kly_rhi_texture_destroy(r->rhi, r->tex[t]);
        if (r->nrm[t].id) kly_rhi_texture_destroy(r->rhi, r->nrm[t]);
    }
    if (r->wrap.id) kly_rhi_sampler_destroy(r->rhi, r->wrap);
    if (r->foliage_velocity.id) kly_rhi_pipeline_destroy(r->rhi, r->foliage_velocity);
    free_lists(r);
    kly_vec_free(&r->lists);
    if (r->shape_vb.id) kly_rhi_buffer_destroy(r->rhi, r->shape_vb);
    if (r->shape_ib.id) kly_rhi_buffer_destroy(r->rhi, r->shape_ib);
    if (r->terrain.id) kly_rhi_pipeline_destroy(r->rhi, r->terrain);
    if (r->foliage.id) kly_rhi_pipeline_destroy(r->rhi, r->foliage);
    KlyPipeline extra[] = { r->terrain_lit, r->foliage_lit, r->terrain_depth, r->foliage_depth, r->terrain_shadow,
                            r->foliage_shadow, r->terrain_lit_blend };
    for (int k = 0; k < 2; k++)
        if (r->off[k].buf.id) kly_rhi_buffer_destroy(r->rhi, r->off[k].buf);
    if (r->terrain_velocity.id) kly_rhi_pipeline_destroy(r->rhi, r->terrain_velocity);
    for (size_t i = 0; i < KLY_ARRAY_COUNT(extra); ++i)
        if (extra[i].id) kly_rhi_pipeline_destroy(r->rhi, extra[i]);
    if (r->clamp.id) kly_rhi_sampler_destroy(r->rhi, r->clamp);
    kly_free(r);
}

KlyTerrainRenderStats kly_terrain_render_stats(const KlyTerrainRenderer *r) {
    KlyTerrainRenderStats s = r->stats;
    s.tiles = r->tiles.len;
    return s;
}

/* ---- index lists ---- */

static const IndexSet *index_set(KlyTerrainRenderer *r, uint32_t cq) {
    kly_vec_foreach(IndexSet, s, &r->index_sets) if (s->cq == cq) return s;
    IndexSet s = { .cq = cq, .lods = KLY_MIN(kly_terrain_lod_count(cq), MAX_LODS) };
    KlyTerrainIndexVec all = { 0 }, one = { 0 };
    for (uint32_t l = 0; l < s.lods; ++l)
        for (uint32_t m = 0; m < 16; ++m) {
            kly_terrain_chunk_indices(cq, l, m, &one);
            s.first[l][m] = all.len;
            s.count[l][m] = one.len;
            for (uint32_t k = 0; k < one.len; ++k) kly_vec_push(&all, one.data[k]);
        }
    s.ib = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)all.len * 4, .usage = KLY_BUFFER_INDEX, .name = "terrain indices" });
    kly_rhi_upload_buffer_now(r->rhi, s.ib, 0, all.data, (uint64_t)all.len * 4);
    kly_vec_free(&all);
    kly_vec_free(&one);
    kly_vec_push(&r->index_sets, s);
    return &kly_vec_last(&r->index_sets);
}

/* ---- tile sync ---- */

static KlyTexture texture(KlyTerrainRenderer *r, KlyFormat fmt, uint32_t res, const char *name) {
    return kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = fmt, .width = res, .height = res,
                                                              .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST, .name = name });
}

static GpuTile *gpu_tile(KlyTerrainRenderer *r, const KlyTerrain *t, KlyTerrainColumn c) {
    kly_vec_foreach(GpuTile, g, &r->tiles) if (g->terrain == t && kly_terrain_column_eq(g->col, c)) return g;
    return NULL;
}

static void sync_tile(KlyTerrainRenderer *r, const KlyTerrain *t, const KlyTerrainTile *tile) {
    const KlyTerrainTileData *d = kly_terrain_tile_data(tile);
    GpuTile *g = gpu_tile(r, t, d->column);
    if (g && g->uid != kly_terrain_tile_uid(tile)) {
        tile_gpu_free(r, g);
        kly_vec_swap_remove(&r->tiles, (uint32_t)(g - r->tiles.data));
        g = NULL;
    }
    uint32_t chunks, res = d->resolution, L = d->layer_count, cq = kly_terrain_chunk_quads(res);
    const uint32_t *revs = kly_terrain_tile_chunk_revisions(tile, &chunks);
    uint32_t per = (cq + 1) * (cq + 1);
    if (!g) {
        GpuTile n = { .terrain = t, .uid = kly_terrain_tile_uid(tile), .col = d->column, .chunks = chunks, .cq = cq,
                      .vertex_count = chunks * chunks * per, .off_gen = t->offsets_gen };
        n.vb = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)chunks * chunks * per * sizeof(KlyTerrainVertex),
                                                                .usage = KLY_BUFFER_STORAGE, .name = "terrain tile" });
        n.splat[0] = texture(r, KLY_FORMAT_RGBA8_UNORM, res, "terrain splat 0-3");
        if (L > 4) n.splat[1] = texture(r, KLY_FORMAT_RGBA8_UNORM, res, "terrain splat 4-7");
        n.holes = texture(r, KLY_FORMAT_R8_UNORM, res, "terrain holes");
        n.chunk_rev = KLY_NEW_ARRAY(uint32_t, (size_t)chunks * chunks);
        n.chunk_lo = KLY_NEW_ARRAY(float, (size_t)chunks * chunks);
        n.chunk_hi = KLY_NEW_ARRAY(float, (size_t)chunks * chunks);
        n.splat_rev = n.holes_rev = UINT32_MAX;
        {
            KlyVec2 ts = kly_terrain_tile_size(t);
            TerrainLayerGpu lc = { kly_rhi_texture_bindless(r->rhi, n.splat[0]),
                                   n.splat[1].id ? kly_rhi_texture_bindless(r->rhi, n.splat[1]) : KLY_BINDLESS_NONE,
                                   kly_rhi_texture_bindless(r->rhi, n.holes), kly_rhi_sampler_bindless(r->rhi, r->clamp), res, L,
                                   { ts.x, ts.y } };
            n.layer_consts = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = sizeof lc, .usage = KLY_BUFFER_STORAGE,
                                                                             .name = "terrain layer constants" });
            if (n.layer_consts.id) kly_rhi_upload_buffer_now(r->rhi, n.layer_consts, 0, &lc, sizeof lc);
        }
        for (uint32_t i = 0; i < chunks * chunks; ++i) n.chunk_rev[i] = revs[i] - 1; /* all stale */
        kly_vec_push(&r->tiles, n);
        g = &kly_vec_last(&r->tiles);
    }
    g->used = true;
    if (g->off_gen != t->offsets_gen) { /* other static offsets: every chunk's heights move */
        for (uint32_t i = 0; i < chunks * chunks; ++i) g->chunk_rev[i] = revs[i] - 1;
        g->off_gen = t->offsets_gen;
    }
    /* Dirty chunks, uploaded in runs of consecutive chunks. */
    KlyTerrainVertex *v = NULL;
    for (uint32_t i = 0; i < chunks * chunks;) {
        if (g->chunk_rev[i] == revs[i]) {
            i++;
            continue;
        }
        uint32_t j = i;
        while (j < chunks * chunks && g->chunk_rev[j] != revs[j]) j++;
        v = kly_realloc(v, sizeof *v * per * (j - i));
        for (uint32_t k = i; k < j; ++k) {
            KlyTerrainVertex *cv = &v[(size_t)(k - i) * per];
            kly_terrain_chunk_vertices(t, tile, k % chunks, k / chunks, cv);
            float lo = cv[0].y, hi = cv[0].y;
            for (uint32_t m = 1; m < per; ++m) lo = cv[m].y < lo ? cv[m].y : lo, hi = cv[m].y > hi ? cv[m].y : hi;
            g->chunk_lo[k] = lo;
            g->chunk_hi[k] = hi;
            g->chunk_rev[k] = revs[k];
        }
        kly_rhi_upload_buffer_now(r->rhi, g->vb, (uint64_t)i * per * sizeof *v, v, (uint64_t)(j - i) * per * sizeof *v);
        r->stats.chunk_uploads += j - i;
        i = j;
    }
    kly_free(v);
    size_t n = (size_t)res * res;
    if (g->splat_rev != kly_terrain_tile_splat_revision(tile)) {
        uint8_t *px = KLY_NEW_ARRAY(uint8_t, n * 4);
        for (uint32_t half = 0; half < (L > 4 ? 2u : 1u); ++half) {
            memset(px, 0, n * 4);
            for (size_t i = 0; i < n; ++i)
                for (uint32_t l = half * 4; l < L && l < half * 4 + 4; ++l) px[i * 4 + (l - half * 4)] = d->splat[i * L + l];
            kly_rhi_upload_texture_now(r->rhi, g->splat[half], 0, 0, px, n * 4, KLY_RHI_ACCESS_SHADER_READ);
            r->stats.texture_uploads++;
        }
        kly_free(px);
        g->splat_rev = kly_terrain_tile_splat_revision(tile);
    }
    if (g->holes_rev != kly_terrain_tile_holes_revision(tile)) {
        uint8_t *px = KLY_NEW_ARRAY(uint8_t, n);
        for (size_t i = 0; i < n; ++i) px[i] = terrain_hole_get(d->holes, (uint32_t)i) ? 255 : 0;
        kly_rhi_upload_texture_now(r->rhi, g->holes, 0, 0, px, n, KLY_RHI_ACCESS_SHADER_READ);
        r->stats.texture_uploads++;
        kly_free(px);
        g->holes_rev = kly_terrain_tile_holes_revision(tile);
    }
}

static MeshFoliage *mesh_of(KlyTerrainRenderer *r, const KlyTerrain *t, uint32_t type) {
    kly_vec_foreach(MeshFoliage, m, &r->meshes) if (m->terrain == t && m->type == type) return m;
    return NULL;
}

/* Variants a type's instances spread over: the built-in shape's, one mesh. */
static uint32_t type_variants(KlyTerrainRenderer *r, const KlyTerrain *t, uint32_t type, const KlyFoliageType *f) {
    if (f->mesh) {
        const MeshFoliage *m = mesh_of(r, t, type);
        return m && m->variants ? m->variants : 1u;
    }
    return kly_foliage_shape_variants((KlyFoliageShape)(f->shape < KLY_FOLIAGE_SHAPE_COUNT ? f->shape : 0));
}

static int u64_cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void sync_foliage(KlyTerrainRenderer *r, const KlyTerrain *t, FoliageSet **out) {
    FoliageSet *fs = NULL;
    kly_vec_foreach(FoliageSet, it, &r->foliage_sets) if (it->terrain == t) fs = it;
    if (!fs) {
        kly_vec_push(&r->foliage_sets, (FoliageSet){ .terrain = t, .rev = kly_terrain_foliage_revision(t) - 1 });
        fs = &kly_vec_last(&r->foliage_sets);
    }
    *out = fs;
    const KlyTerrainSettings *ts = kly_terrain_settings(t);
    uint64_t types_key = 0;
    for (uint32_t f = 0; f < ts->foliage_count; ++f) {
        const KlyFoliageType *ft = &ts->foliage[f];
        /* the variants (shape, model, scale range for young trees) */
        types_key = kly_hash_combine(types_key, type_variants(r, t, f, ft) + f * 16u + ft->shape * 4096u);
        types_key = kly_hash_combine(types_key, kly_hash_bytes(&ft->min_scale, sizeof ft->min_scale * 2, 0));
        types_key = kly_hash_combine(types_key, kly_hash_bytes(&ft->size, sizeof ft->size, ft->mesh != 0)); /* crowding */
    }
    if (fs->rev == kly_terrain_foliage_revision(t) && fs->types_key == types_key) return;
    foliage_set_clear(r, fs);
    fs->rev = kly_terrain_foliage_revision(t);
    fs->types_key = types_key;
    uint32_t nz = kly_terrain_foliage_zones(t, NULL, 0);
    KlyZoneKey *zones = KLY_NEW_ARRAY(KlyZoneKey, nz ? nz : 1);
    kly_terrain_foliage_zones(t, zones, nz);
    uint32_t types = ts->foliage_count;
    for (uint32_t zi = 0; zi < nz; ++zi) {
        uint32_t n;
        const KlyFoliageInstance *inst = kly_terrain_foliage(t, zones[zi], &n);
        if (!n) continue;
        FoliageZoneGpu z = { .origin = kly_terrain_zone_origin(t, zones[zi]) };
        FoliageGpuInstance *gi = KLY_NEW_ARRAY(FoliageGpuInstance, n);
        /* trees: how crowded each crown is, and how old the tree */
        float *crowd = KLY_NEW_ARRAY(float, n), *age = KLY_NEW_ARRAY(float, n);
        kly_foliage_crowding(ts, inst, n, crowd, age);
        /* sort key: variant, bucket z, bucket x, then the instance's index */
        uint64_t *keys = KLY_NEW_ARRAY(uint64_t, n);
        uint32_t k = 0;
        for (uint32_t f = 0; f < types; ++f) {
            uint32_t nv = type_variants(r, t, f, &ts->foliage[f]), nk = 0;
            for (uint32_t i = 0; i < n; ++i) {
                if (inst[i].type != f) continue;
                uint64_t v = (ts->foliage[f].mesh ? kly_foliage_instance_pick(&inst[i])
                                                  : kly_foliage_instance_variant(&ts->foliage[f], &inst[i])) % nv;
                uint64_t bx = (uint64_t)((int64_t)floorf(inst[i].pos.x / FOLIAGE_BUCKET) + 2048) & 0xfffu;
                uint64_t bz = (uint64_t)((int64_t)floorf(inst[i].pos.z / FOLIAGE_BUCKET) + 2048) & 0xfffu;
                keys[nk++] = v << 56 | bz << 44 | bx << 32 | i;
            }
            qsort(keys, nk, sizeof *keys, u64_cmp);
            uint32_t at = 0;
            for (uint32_t v = 0; v < KLY_FOLIAGE_VARIANTS; ++v) {
                z.run_at[f * KLY_FOLIAGE_VARIANTS + v] = z.runs.len;
                while (at < nk && (keys[at] >> 56) == v) {
                    uint64_t bucket = keys[at] >> 32;
                    FoliageRun run = { .first = k, .lo = { 1e30f, 1e30f, 1e30f }, .hi = { -1e30f, -1e30f, -1e30f } };
                    for (; at < nk && (keys[at] >> 32) == bucket; ++at) {
                        const KlyFoliageInstance *in = &inst[keys[at] & 0xffffffffu];
                        gi[k++] = (FoliageGpuInstance){ { in->pos.x, in->pos.y, in->pos.z }, in->yaw, in->scale,
                                                        kly_foliage_instance_random(in),
                                                        crowd[keys[at] & 0xffffffffu], age[keys[at] & 0xffffffffu] };
                        const float p[3] = { in->pos.x, in->pos.y, in->pos.z };
                        for (int c = 0; c < 3; ++c) run.lo[c] = KLY_MIN(run.lo[c], p[c]), run.hi[c] = KLY_MAX(run.hi[c], p[c]);
                    }
                    run.count = k - run.first;
                    kly_vec_push(&z.runs, run);
                }
            }
        }
        for (uint32_t f = types * KLY_FOLIAGE_VARIANTS; f <= KLY_TERRAIN_MAX_FOLIAGE * KLY_FOLIAGE_VARIANTS; ++f) z.run_at[f] = z.runs.len;
        kly_free(keys);
        kly_free(crowd);
        kly_free(age);
        if (k) {
            z.inst = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)k * sizeof *gi, .usage = KLY_BUFFER_STORAGE, .name = "foliage" });
            kly_rhi_upload_buffer_now(r->rhi, z.inst, 0, gi, (uint64_t)k * sizeof *gi);
            kly_vec_push(&fs->zones, z);
        } else {
            kly_vec_free(&z.runs);
        }
        kly_free(gi);
    }
    kly_free(zones);
}

void kly_terrain_renderer_set_foliage_mesh(KlyTerrainRenderer *r, const KlyTerrain *t, uint32_t type, const KlyFoliageMesh *m) {
    if (!r || !t || type >= KLY_TERRAIN_MAX_FOLIAGE) return;
    MeshFoliage *old = mesh_of(r, t, type);
    if (old && m && old->key == m->key && m->key) { /* same geometry: only the materials may change */
        mesh_slots_set(r, old, m);
        return;
    }
    if (old) { /* destruction waits for the frames drawing it */
        mesh_foliage_free(r, old);
        kly_vec_swap_remove(&r->meshes, (uint32_t)(old - r->meshes.data));
    }
    if (!m || !m->lod_count) return;
    MeshFoliage mf = { .terrain = t, .type = type, .key = m->key };
    mf.variants = KLY_CLAMP(m->variant_count, 1u, KLY_FOLIAGE_VARIANTS);
    /* variant v's levels */
    const KlyFoliageMeshLod *vl[KLY_FOLIAGE_VARIANTS][KLY_FOLIAGE_LODS];
    uint32_t vn[KLY_FOLIAGE_VARIANTS];
    for (uint32_t v = 0; v < mf.variants; ++v) {
        vn[v] = KLY_CLAMP(v ? m->more[v - 1].lod_count : m->lod_count, 1u, KLY_FOLIAGE_LODS);
        for (uint32_t l = 0; l < vn[v]; ++l) vl[v][l] = v ? &m->more[v - 1].lods[l] : &m->lods[l];
        mf.lods = KLY_MAX(mf.lods, vn[v]);
    }
    FoliageVertexVec verts = { 0 };
    U32Vec idx = { 0 };
    float top = 1e-3f, bottom = 0, reach = 0;
    for (uint32_t v = 0; v < mf.variants; ++v)
        for (uint32_t l = 0; l < vn[v]; ++l)
            for (uint32_t i = 0; i < vl[v][l]->vertex_count; ++i) top = KLY_MAX(top, vl[v][l]->positions[i].y);
    for (uint32_t v = 0; v < mf.variants; ++v) {
        for (uint32_t l = 0; l < mf.lods; ++l) {
            if (l >= vn[v]) { /* fewer levels: the last one again */
                mf.lod[v][l] = mf.lod[v][vn[v] - 1];
                continue;
            }
            const KlyFoliageMeshLod *ml = vl[v][l];
            mf.lod[v][l] = (ShapeRange){ idx.len, ml->index_count, (int32_t)verts.len };
            for (uint32_t i = 0; i < ml->vertex_count; ++i) {
                KlyVec3 p = ml->positions[i];
                uint32_t slot = SLOT_MESH + (ml->slots ? KLY_MIN((uint32_t)ml->slots[i], MESH_SLOTS - 1) : 0u);
                float h = KLY_CLAMP(p.y / top, 0.0f, 1.0f);
                uint32_t bend = (uint32_t)(powf(h, 1.5f) * 255.0f + 0.5f);
                kly_vec_push(&verts, foliage_vertex(p, ml->normals ? ml->normals[i] : kly_v3(0, 1, 0), ml->uvs ? ml->uvs[i] : kly_v2(0, 0),
                                                    slot, bend, 255, 0));
                reach = KLY_MAX(reach, sqrtf(p.x * p.x + p.z * p.z));
                bottom = KLY_MIN(bottom, p.y);
            }
            for (uint32_t i = 0; i < ml->index_count; ++i) kly_vec_push(&idx, ml->indices[i] < ml->vertex_count ? ml->indices[i] : 0u);
        }
    }
    mf.reach = reach, mf.top = top, mf.bottom = bottom;
    if (verts.len && idx.len) {
        mf.vb = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)verts.len * sizeof(FoliageVertexGpu), .usage = KLY_BUFFER_STORAGE, .name = "foliage mesh" });
        mf.ib = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)idx.len * 4, .usage = KLY_BUFFER_INDEX, .name = "foliage mesh indices" });
        mesh_slots_set(r, &mf, m);
        if (mf.vb.id && mf.ib.id && mf.slots.id) {
            kly_rhi_upload_buffer_now(r->rhi, mf.vb, 0, verts.data, (uint64_t)verts.len * sizeof(FoliageVertexGpu));
            kly_rhi_upload_buffer_now(r->rhi, mf.ib, 0, idx.data, (uint64_t)idx.len * 4);
            kly_vec_push(&r->meshes, mf);
        } else {
            mesh_foliage_free(r, &mf);
        }
    }
    kly_vec_free(&verts);
    kly_vec_free(&idx);
}

bool kly_terrain_renderer_has_foliage_mesh(const KlyTerrainRenderer *r, const KlyTerrain *t, uint32_t type, uint64_t key) {
    if (!r) return false;
    kly_vec_foreach(const MeshFoliage, m, &r->meshes) if (m->terrain == t && m->type == type) return m->key == key;
    return false;
}

/* ---- passes ---- */

enum { MODE_PLAIN, MODE_LIT, MODE_DEPTH, MODE_SHADOW, MODE_LIT_BLEND, MODE_SURFACE, MODE_VELOCITY };

typedef struct SetupData {
    uint32_t view_count;
    ViewData views[KLY_TERRAIN_SHADOW_VIEWS];
    Materials mats;
    KlyRgBuffer view_bufs[KLY_TERRAIN_SHADOW_VIEWS], mat_buf;
} SetupData;

static void exec_setup(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const SetupData *d = data;
    for (uint32_t i = 0; i < d->view_count; ++i)
        kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->view_bufs[i]), 0, &d->views[i], sizeof d->views[i]);
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->mat_buf), 0, &d->mats, sizeof d->mats);
}

typedef struct DrawData {
    KlyTerrainRenderer *r;
    uint32_t mode, view_count;
    /* lit views: splat layers drawn with shader-graph materials */
    KlyTerrainLayerMaterial layers[KLY_TERRAIN_MAX_LAYERS];
    uint32_t layer_count;
    uint32_t frame;
    const DrawVec *lists[KLY_TERRAIN_SHADOW_VIEWS];
    KlyRgBuffer view_bufs[KLY_TERRAIN_SHADOW_VIEWS], mat_buf, light_view;
    KlyRect rects[KLY_TERRAIN_SHADOW_VIEWS]; /* shadow cascades / atlas tiles */
    KlyRgBuffer offsets;      /* the material layers' vertex offsets (0 = none) */
    KlyFoliageMaterial foliage_mats[KLY_TERRAIN_MAX_FOLIAGE]; /* per type (pipeline 0 = its colour) */
    uint32_t mesh_types;      /* bit f: type f is drawn from a model (its own materials) */
    uint32_t sway_types;      /* velocity: bit f: built-in drawing of type f sways in the wind */
    KlyRgBuffer mat_views[KLY_TERRAIN_SHADOW_VIEWS]; /* depth / shadow: the renderer's view constants (0 = none) */
    float foliage_size[KLY_TERRAIN_MAX_FOLIAGE];
    KlyRgTexture surface[5];  /* lit views with material layers: their blended surface, toon share (0 = none) */
    /* motion vectors: last frame's offsets, the view's depth, whether the
     * chunks move (animated layers); foliage types by velocity_pipeline */
    KlyRgBuffer prev_offsets;
    KlyRgTexture depth;
    bool chunks;
} DrawData;

static void pipelines(const KlyTerrainRenderer *r, uint32_t mode, KlyPipeline out[2]) {
    switch (mode) {
    case MODE_LIT: out[0] = r->terrain_lit, out[1] = r->foliage_lit; break;
    case MODE_LIT_BLEND: out[0] = r->terrain_lit_blend, out[1] = r->foliage_lit; break;
    case MODE_DEPTH: out[0] = r->terrain_depth, out[1] = r->foliage_depth; break;
    case MODE_SHADOW: out[0] = r->terrain_shadow, out[1] = r->foliage_shadow; break;
    default: out[0] = r->terrain, out[1] = r->foliage; break;
    }
}

/* The material layers' surfaces: each chunk again per layer, the
 * material's surface weighted by its layer's share added into the targets. */
static void exec_surface(KlyCmd *cmd, const DrawData *d, uint32_t lv, uint32_t offs) {
    if (lv == KLY_BINDLESS_NONE) return;
    for (uint32_t li = 0; li < d->layer_count; ++li) {
        const KlyTerrainLayerMaterial *lm = &d->layers[li];
        kly_cmd_bind_pipeline(cmd, lm->pipeline);
        uint32_t bound_ib = 0;
        kly_vec_foreach(const DrawCmd, c, d->lists[0]) {
            if (c->foliage || !c->layer_consts) continue;
            if (bound_ib != c->ib.id) {
                kly_cmd_bind_index_buffer(cmd, c->ib, 0, false);
                bound_ib = c->ib.id;
            }
            const TerrainPush *tp = (const TerrainPush *)(const void *)c->push;
            MaterialPush mp = { .view = lv, .vertices = tp->vertices, .instances = KLY_BINDLESS_NONE,
                                .materials = lm->materials, .material = lm->material, .sampler = lm->sampler, .fade = 1.0f,
                                .draw_flags = lm->layer << 8, .zone_offset = { tp->offset[0], tp->offset[1], tp->offset[2] },
                                .frame = d->frame, .prev_instances = KLY_BINDLESS_NONE, .prev_positions = offs,
                                .depth = KLY_BINDLESS_NONE, .textures = lm->textures, .morph = tp->off_base,
                                .attrs = KLY_BINDLESS_NONE, .layer = c->layer_consts, .placements = KLY_BINDLESS_NONE,
                                .placement = KLY_BINDLESS_NONE };
            kly_cmd_push_constants(cmd, &mp, sizeof mp, 0);
            kly_cmd_draw_indexed(cmd, c->index_count, 1, c->first_index, c->vertex_offset, 0);
        }
    }
}

/* Motion vectors: the chunks with both frames' offsets (when layers
 * animate them), foliage types whose materials animate their offsets. */
static void exec_velocity(KlyCmd *cmd, const KlyRgContext *ctx, const DrawData *d) {
    KlyRhi *rhi = kly_rg_rhi(ctx);
    uint32_t view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_bufs[0]));
    uint32_t lv = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->light_view));
    uint32_t mats = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->mat_buf));
    uint32_t depth = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->depth));
    uint32_t offs = d->offsets.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->offsets)) : KLY_BINDLESS_NONE;
    uint32_t poffs = d->prev_offsets.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->prev_offsets)) : KLY_BINDLESS_NONE;
    uint32_t bound_ib = 0, bound = UINT32_MAX;
    kly_vec_foreach(const DrawCmd, c, d->lists[0]) {
        if (!c->foliage) {
            if (!d->chunks) continue;
            if (bound != 0) kly_cmd_bind_pipeline(cmd, d->r->terrain_velocity), bound = 0;
            if (bound_ib != c->ib.id) kly_cmd_bind_index_buffer(cmd, c->ib, 0, false), bound_ib = c->ib.id;
            uint32_t push[24];
            memcpy(push, c->push, sizeof push);
            TerrainPush *tp = (TerrainPush *)(void *)push;
            tp->view = view;
            tp->materials = mats;
            tp->light_view = lv;
            tp->offsets = offs;
            tp->surface[0] = poffs;
            tp->surface[1] = depth;
            kly_cmd_push_constants(cmd, push, sizeof(TerrainPush), 0);
            kly_cmd_draw_indexed(cmd, c->index_count, c->instance_count, c->first_index, c->vertex_offset, c->first_instance);
            continue;
        }
        const FoliagePush *fpc = (const FoliagePush *)(const void *)c->push;
        const KlyFoliageMaterial *fm = fpc->type < KLY_TERRAIN_MAX_FOLIAGE ? &d->foliage_mats[fpc->type] : NULL;
        if (fm && !fm->velocity_pipeline.id && fpc->type < KLY_TERRAIN_MAX_FOLIAGE && (d->sway_types >> fpc->type) & 1u) {
            /* the built-in drawing, swaying in the wind */
            if (bound != 1) kly_cmd_bind_pipeline(cmd, d->r->foliage_velocity), bound = 1;
            if (bound_ib != c->ib.id) kly_cmd_bind_index_buffer(cmd, c->ib, 0, false), bound_ib = c->ib.id;
            uint32_t push[24];
            memcpy(push, c->push, sizeof push);
            FoliagePush *fpp = (FoliagePush *)(void *)push;
            fpp->view = view;
            fpp->materials = mats;
            fpp->light_view = lv;
            fpp->frame = d->frame;
            fpp->depth = depth;
            kly_cmd_push_constants(cmd, push, sizeof(FoliagePush), 0);
            kly_cmd_draw_indexed(cmd, c->index_count, c->instance_count, c->first_index, c->vertex_offset, c->first_instance);
            continue;
        }
        if (!fm || !fm->velocity_pipeline.id) continue;
        kly_cmd_bind_pipeline(cmd, fm->velocity_pipeline);
        bound = UINT32_MAX;
        if (bound_ib != c->ib.id) kly_cmd_bind_index_buffer(cmd, c->ib, 0, false), bound_ib = c->ib.id;
        uint32_t skipw;
        memcpy(&skipw, &fpc->skip, 4);
        MaterialPush mp = { .view = lv, .vertices = fpc->vertices, .instances = fpc->instances, .materials = fm->materials,
                            .material = fm->material, .sampler = fm->sampler, .fade = 1.0f, .draw_flags = FOLIAGE_COVERAGE,
                            .zone_offset = { fpc->offset[0], fpc->offset[1], fpc->offset[2] }, .frame = d->frame,
                            .prev_instances = KLY_BINDLESS_NONE, .prev_positions = KLY_BINDLESS_NONE, .depth = depth,
                            .textures = fm->textures, .morph = KLY_BINDLESS_NONE, .morph_t = d->foliage_size[fpc->type],
                            .attrs = mats, .layer = skipw, .placements = KLY_BINDLESS_NONE,
                            .placement = fpc->type | fpc->lod << 8 };
        kly_cmd_push_constants(cmd, &mp, sizeof mp, 0);
        kly_cmd_draw_indexed(cmd, c->index_count, c->instance_count, c->first_index, c->vertex_offset, c->first_instance);
    }
}

static void exec_draw(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const DrawData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    if (d->mode == MODE_VELOCITY) {
        exec_velocity(cmd, ctx, d);
        return;
    }
    uint32_t mats = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->mat_buf));
    uint32_t lv = d->light_view.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->light_view)) : KLY_BINDLESS_NONE;
    uint32_t offs = d->offsets.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->offsets)) : KLY_BINDLESS_NONE;
    uint32_t surf[5] = { KLY_BINDLESS_NONE, KLY_BINDLESS_NONE, KLY_BINDLESS_NONE, KLY_BINDLESS_NONE, KLY_BINDLESS_NONE };
    for (int k = 0; k < 5; k++)
        if (d->surface[k].id) surf[k] = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->surface[k]));
    if (d->mode == MODE_SURFACE) {
        exec_surface(cmd, d, lv, offs);
        return;
    }
    KlyPipeline pipes[2];
    pipelines(d->r, d->mode, pipes);
    for (uint32_t vi = 0; vi < d->view_count; ++vi) {
        if (d->mode == MODE_SHADOW) {
            KlyRect rc = d->rects[vi];
            kly_cmd_set_viewport(cmd, (float)rc.x, (float)rc.y, (float)rc.width, (float)rc.height, 0, 1);
            kly_cmd_set_scissor(cmd, rc);
        }
        uint32_t view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_bufs[vi]));
        int bound = -1;
        uint32_t bound_ib = 0;
        kly_vec_foreach(const DrawCmd, c, d->lists[vi]) {
            const FoliagePush *fpc = c->foliage ? (const FoliagePush *)(const void *)c->push : NULL;
            const KlyFoliageMaterial *fm = fpc && fpc->type < KLY_TERRAIN_MAX_FOLIAGE ? &d->foliage_mats[fpc->type] : NULL;
            bool lit = d->mode == MODE_LIT || d->mode == MODE_LIT_BLEND;
            /* depth and shadows: a clipping material's vs_foliage + fs_depth on the renderer's view constants */
            uint32_t mview = lit ? lv
                             : d->mat_views[vi].id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->mat_views[vi]))
                                                   : KLY_BINDLESS_NONE;
            KlyPipeline mpipe = !fm ? (KlyPipeline){ 0 }
                                : lit ? fm->pipeline
                                : d->mode == MODE_DEPTH ? fm->depth_pipeline
                                : d->mode == MODE_SHADOW ? fm->shadow_pipeline
                                                         : (KlyPipeline){ 0 };
            if (!mpipe.id || mview == KLY_BINDLESS_NONE) fm = NULL;
            if (fm && fpc->type < KLY_TERRAIN_MAX_FOLIAGE && d->mesh_types & (1u << fpc->type)) fm = NULL; /* models draw their own materials */
            if (fm) { /* a foliage material: the contract's vs_foliage + fs_lit (fs_depth) */
                kly_cmd_bind_pipeline(cmd, mpipe);
                bound = -1;
                if (bound_ib != c->ib.id) {
                    kly_cmd_bind_index_buffer(cmd, c->ib, 0, false);
                    bound_ib = c->ib.id;
                }
                uint32_t skipw;
                memcpy(&skipw, &fpc->skip, 4);
                MaterialPush mp = { .view = mview, .vertices = fpc->vertices, .instances = fpc->instances, .materials = fm->materials,
                                    .material = fm->material, .sampler = fm->sampler, .fade = 1.0f,
                                    .draw_flags = FOLIAGE_COVERAGE,
                                    .zone_offset = { fpc->offset[0], fpc->offset[1], fpc->offset[2] }, .frame = d->frame,
                                    .prev_instances = KLY_BINDLESS_NONE, .prev_positions = KLY_BINDLESS_NONE,
                                    .depth = KLY_BINDLESS_NONE, .textures = fm->textures, .morph = KLY_BINDLESS_NONE,
                                    .morph_t = d->foliage_size[fpc->type], .attrs = mats, .layer = skipw,
                                    .placements = KLY_BINDLESS_NONE, .placement = fpc->type | fpc->lod << 8 };
                kly_cmd_push_constants(cmd, &mp, sizeof mp, 0);
                kly_cmd_draw_indexed(cmd, c->index_count, c->instance_count, c->first_index, c->vertex_offset, c->first_instance);
                continue;
            }
            if (bound != (int)c->foliage) {
                kly_cmd_bind_pipeline(cmd, pipes[c->foliage ? 1 : 0]);
                bound = c->foliage;
            }
            if (bound_ib != c->ib.id) {
                kly_cmd_bind_index_buffer(cmd, c->ib, 0, false);
                bound_ib = c->ib.id;
            }
            uint32_t push[24];
            memcpy(push, c->push, sizeof push);
            push[0] = view;
            if (c->foliage) {
                FoliagePush *fpp = (FoliagePush *)(void *)push;
                fpp->materials = mats;
                fpp->light_view = mview; /* time and temporal AA (lit: also the lighting) */
                fpp->frame = d->frame;
            } else {
                push[6] = mats;
                push[9] = lv;
                TerrainPush *tp = (TerrainPush *)(void *)push;
                tp->offsets = offs;
                memcpy(tp->surface, surf, sizeof tp->surface);
                tp->surface_share = surf[4];
            }
            kly_cmd_push_constants(cmd, push, c->foliage ? sizeof(FoliagePush) : sizeof(TerrainPush), 0);
            kly_cmd_draw_indexed(cmd, c->index_count, c->instance_count, c->first_index, c->vertex_offset, c->first_instance);
        }
    }
}

static DrawVec *new_list(KlyTerrainRenderer *r) {
    uint64_t frame = kly_rhi_frame_index(r->rhi);
    if (frame != r->frame) {
        free_lists(r); /* the graphs that used them have executed */
        r->frame = frame;
    }
    DrawVec *l = KLY_NEW(DrawVec);
    kly_vec_push(&r->lists, l);
    return l;
}

/* The materials buffer of a view: layer colours and styles, the textures,
 * the wind, and per foliage type its colours, size, wind weight and
 * distances (the far one within the view's foliage distance). */
static void fill_materials(const KlyTerrainRenderer *r, const KlyTerrain *t, const KlyTerrainView *v, Materials *m) {
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    KlyRhi *rhi = r->rhi;
    memset(m, 0, sizeof *m);
    for (uint32_t l = 0; l < s->layer_count; ++l) {
        memcpy(m->layer_color[l], &s->layers[l].color, sizeof m->layer_color[l]);
        m->detail[l] = s->layers[l].detail;
        m->layer_style[l] = s->layers[l].style;
    }
    static const KlyProcTexture styles[4] = { KLY_PROC_TEX_GROUND_GRASS, KLY_PROC_TEX_GROUND_DIRT, KLY_PROC_TEX_GROUND_ROCK,
                                              KLY_PROC_TEX_GROUND_SAND };
    for (int k = 0; k < 4; ++k) {
        m->style_tex[k * 2] = kly_rhi_texture_bindless(rhi, r->tex[styles[k]]);
        m->style_tex[k * 2 + 1] = kly_rhi_texture_bindless(rhi, r->nrm[styles[k]]);
    }
    static const int slot_tex[KLY_PROC_SLOT_COUNT] = { KLY_PROC_TEX_BLADE, KLY_PROC_TEX_BLADE, KLY_PROC_TEX_FLOWER,
                                                       KLY_PROC_TEX_FLOWER, KLY_PROC_TEX_LEAVES, KLY_PROC_TEX_LEAVES, KLY_PROC_TEX_NEEDLES,
                                                       KLY_PROC_TEX_NEEDLES, KLY_PROC_TEX_BARK, KLY_PROC_TEX_STONE, KLY_PROC_TEX_BIRCH_BARK };
    for (uint32_t k = 0; k < 16; ++k) m->slot_tex[k] = KLY_BINDLESS_NONE;
    for (uint32_t k = 0; k < KLY_PROC_SLOT_COUNT; ++k)
        if (slot_tex[k] >= 0) m->slot_tex[k] = kly_rhi_texture_bindless(rhi, r->tex[slot_tex[k]]);
    m->slot_tex[15] = kly_rhi_sampler_bindless(rhi, r->wrap);
    float wa = s->wind.direction_deg * KLY_DEG2RAD;
    m->wind[0] = cosf(wa), m->wind[1] = sinf(wa), m->wind[2] = s->wind.strength;
    if (v->wind) {
        float speed = sqrtf(v->wind->x * v->wind->x + v->wind->z * v->wind->z);
        if (speed > 1e-4f) m->wind[0] = v->wind->x / speed, m->wind[1] = v->wind->z / speed;
        m->wind[2] = s->wind.strength * speed / 5.0f;
    }
    float view_far = v->foliage_distance > 0 ? v->foliage_distance : 400.0f;
    for (uint32_t f = 0; f < s->foliage_count; ++f) {
        const KlyFoliageType *ft = &s->foliage[f];
        FoliageTypeGpu *g = &m->types[f];
        KlyVec4 stem = kly_foliage_type_stem_color(ft);
        float dist[3];
        uint32_t lods = kly_foliage_type_distances(ft, dist);
        const MeshFoliage *mesh = ft->mesh ? mesh_of((KlyTerrainRenderer *)r, t, f) : NULL;
        if (mesh) lods = mesh->lods;
        memcpy(g->color, &ft->color, sizeof(float) * 3);
        g->color[3] = ft->size;
        memcpy(g->stem, &stem, sizeof(float) * 3);
        g->stem[3] = kly_foliage_type_wind(ft);
        g->lod[0] = dist[0], g->lod[1] = dist[1] > dist[0] ? dist[1] : dist[0] * 3.0f;
        g->lod[2] = KLY_MIN(dist[2], view_far), g->lod[3] = (float)lods;
        g->mesh_slots = mesh && mesh->slots.id ? kly_rhi_buffer_bindless(rhi, mesh->slots) : KLY_BINDLESS_NONE;
    }
}

/* Syncs the GPU copies with the terrain (dropping tiles that left) and its
 * foliage. False when there is nothing to draw. */
static bool sync(KlyTerrainRenderer *r, KlyTerrain *t, FoliageSet **fs) {
    kly_vec_foreach(GpuTile, gt, &r->tiles) if (gt->terrain == t) gt->used = false;
    for (uint32_t i = 0, n = kly_terrain_tile_count(t); i < n; ++i) sync_tile(r, t, kly_terrain_tile_at(t, i));
    for (uint32_t i = 0; i < r->tiles.len;) {
        GpuTile *gt = &r->tiles.data[i];
        if (gt->terrain == t && !gt->used) {
            tile_gpu_free(r, gt);
            kly_vec_swap_remove(&r->tiles, i);
        } else {
            i++;
        }
    }
    sync_foliage(r, t, fs);
    /* each tile's place in the offsets buffer (tile order: deterministic) */
    uint32_t base = 0;
    kly_vec_foreach(GpuTile, gt, &r->tiles) if (gt->terrain == t) {
        gt->off_base = base;
        base += gt->vertex_count;
    }
    return kly_terrain_tile_count(t) || (*fs)->zones.len;
}

static KlyMat4 view_proj(const KlyTerrainView *v) {
    KlyMat4 view = v->view;
    view.m[12] = view.m[13] = view.m[14] = 0.0f;
    return kly_mat4_mul(v->proj, view);
}

/* Draws of the visible chunks (culled by `cull_vp`, LODs from the camera)
 * and the foliage in range. Stats are counted for the main pass only. */
/* Which pass a list is for: shadows and motion vectors draw small plants
 * (grass, flowers) only near the camera, in their first level, where
 * their shadows and motion can be seen; other plants their first two. */
enum { LIST_MAIN, LIST_SHADOW, LIST_VELOCITY };

static DrawVec *build_list(KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v, const FoliageSet *fs,
                           KlyMat4 cull_vp, bool stats, uint32_t pass) {
    KlyRhi *rhi = r->rhi;
    const KlyTerrainSettings *s = kly_terrain_settings(t);
    KlyVec2 spacing = kly_terrain_spacing(t), tsize = kly_terrain_tile_size(t);
    KlyFrustum fr = kly_frustum_from_matrix(cull_vp);
    DrawVec *list = new_list(r);
    KlyTerrainLodVec lods = { 0 };
    kly_terrain_select_lods(t, v->camera, &v->lod, &lods);
    if (stats) {
        r->stats.chunks_drawn = r->stats.chunks_culled = 0;
        r->stats.triangles = 0;
        r->stats.foliage_instances = 0;
        r->stats.foliage_draws = 0;
    }
    kly_vec_foreach(KlyTerrainLodTile, lt, &lods) {
        GpuTile *gt = gpu_tile(r, t, lt->column);
        if (!gt) continue;
        const IndexSet *is = index_set(r, gt->cq);
        KlyDVec3 o = kly_terrain_column_origin(t, lt->column);
        KlyVec3 off = kly_v3((float)(o.x - v->camera.x), (float)(o.y - v->camera.y), (float)(o.z - v->camera.z));
        double wrap = 4096.0;
        TerrainPush tp = {
            .vertices = kly_rhi_buffer_bindless(rhi, gt->vb),
            .splat0 = kly_rhi_texture_bindless(rhi, gt->splat[0]),
            .splat1 = gt->splat[1].id ? kly_rhi_texture_bindless(rhi, gt->splat[1]) : KLY_BINDLESS_NONE,
            .holes = kly_rhi_texture_bindless(rhi, gt->holes),
            .sampler = kly_rhi_sampler_bindless(rhi, r->clamp),
            .res = s->resolution,
            .layers = s->layer_count,
            .offset = { off.x, off.y, off.z },
            .tile_size = { tsize.x, tsize.y },
            .noise_origin = { (float)(o.x - floor(o.x / wrap) * wrap), (float)(o.z - floor(o.z / wrap) * wrap) },
            .offsets = KLY_BINDLESS_NONE, /* patched at execution when the frame has offsets */
            .off_base = gt->off_base,
            .surface = { KLY_BINDLESS_NONE, KLY_BINDLESS_NONE, KLY_BINDLESS_NONE, KLY_BINDLESS_NONE }, .surface_share = KLY_BINDLESS_NONE,
        };
        float cw = (float)gt->cq * spacing.x, ch = (float)gt->cq * spacing.y;
        uint32_t per = (gt->cq + 1) * (gt->cq + 1);
        for (uint32_t cz = 0; cz < lt->chunks; ++cz)
            for (uint32_t cx = 0; cx < lt->chunks; ++cx) {
                uint32_t k = cz * lt->chunks + cx;
                KlyAabb box = { kly_v3(off.x + cx * cw, off.y + gt->chunk_lo[k], off.z + cz * ch),
                                kly_v3(off.x + (cx + 1) * cw, off.y + gt->chunk_hi[k] + 0.01f, off.z + (cz + 1) * ch) };
                if (!kly_frustum_test_aabb(&fr, box)) {
                    if (stats) r->stats.chunks_culled++;
                    continue;
                }
                uint32_t lod = KLY_MIN((uint32_t)lt->lod[k], is->lods - 1), mask = lt->mask[k];
                DrawCmd c = { .ib = is->ib, .first_index = is->first[lod][mask], .index_count = is->count[lod][mask],
                              .vertex_offset = (int32_t)(k * per), .instance_count = 1,
                              .layer_consts = gt->layer_consts.id ? kly_rhi_buffer_bindless(rhi, gt->layer_consts) : 0 };
                memcpy(c.push, &tp, sizeof tp);
                kly_vec_push(list, c);
                if (stats) {
                    r->stats.chunks_drawn++;
                    r->stats.triangles += c.index_count / 3;
                }
            }
    }
    kly_terrain_lods_free(&lods);
    /* foliage: per zone, type and variant, runs culled by their bounds and
     * drawn by the levels whose distance bands they reach */
    float view_far = v->foliage_distance > 0 ? v->foliage_distance : 400.0f;
    float zone_reach = view_far + 1.5f * KLY_MAX(tsize.x, tsize.y);
    kly_vec_foreach(const FoliageZoneGpu, z, &fs->zones) {
        double dx = z->origin.x + tsize.x * 0.5 - v->camera.x, dz = z->origin.z + tsize.y * 0.5 - v->camera.z;
        if (dx * dx + dz * dz > (double)zone_reach * zone_reach) continue;
        KlyVec3 off = kly_v3((float)(z->origin.x - v->camera.x), (float)(z->origin.y - v->camera.y), (float)(z->origin.z - v->camera.z));
        double wrap = 4096.0;
        float origin[2] = { (float)(z->origin.x - floor(z->origin.x / wrap) * wrap), (float)(z->origin.z - floor(z->origin.z / wrap) * wrap) };
        for (uint32_t f = 0; f < s->foliage_count; ++f) {
            const KlyFoliageType *ft = &s->foliage[f];
            uint32_t shape = ft->shape < KLY_FOLIAGE_SHAPE_COUNT ? ft->shape : 0;
            const MeshFoliage *mesh = ft->mesh ? mesh_of(r, t, f) : NULL;
            if (ft->mesh && !mesh) continue; /* its model isn't here (yet) */
            float dist[3];
            uint32_t nlods = kly_foliage_type_distances(ft, dist);
            if (mesh) nlods = mesh->lods;
            float far = KLY_MIN(dist[2], view_far);
            bool small = !mesh && (shape == KLY_FOLIAGE_GRASS || shape == KLY_FOLIAGE_FLOWER || shape == KLY_FOLIAGE_REED);
            uint32_t pass_lods = pass == LIST_MAIN ? nlods : KLY_MIN(nlods, small ? 1u : 2u);
            if (pass_lods < nlods) far = KLY_MIN(far, dist[pass_lods - 1]);
            float sz = ft->size * ft->max_scale;
            float reach = (mesh ? mesh->reach : r->shape_reach[shape]) * sz, top = (mesh ? mesh->top : r->shape_top[shape]) * sz;
            float bottom = (mesh ? mesh->bottom : r->shape_bottom[shape]) * sz;
            uint32_t nv = type_variants(r, t, f, ft);
            for (uint32_t var = 0; var < nv; ++var) {
                const ShapeRange *ranges = mesh ? mesh->lod[var] : r->shape[shape][var];
                uint32_t pend_first[KLY_FOLIAGE_LODS], pend_count[KLY_FOLIAGE_LODS] = { 0 };
                for (uint32_t ri = z->run_at[f * KLY_FOLIAGE_VARIANTS + var]; ri <= z->run_at[f * KLY_FOLIAGE_VARIANTS + var + 1]; ++ri) {
                    bool end_of_runs = ri == z->run_at[f * KLY_FOLIAGE_VARIANTS + var + 1];
                    bool want[KLY_FOLIAGE_LODS] = { false, false, false };
                    const FoliageRun *run = end_of_runs ? NULL : &z->runs.data[ri];
                    if (run) {
                        KlyAabb box = { kly_v3(off.x + run->lo[0] - reach, off.y + run->lo[1] + bottom, off.z + run->lo[2] - reach),
                                        kly_v3(off.x + run->hi[0] + reach, off.y + run->hi[1] + top, off.z + run->hi[2] + reach) };
                        if (kly_frustum_test_aabb(&fr, box)) {
                            /* distances of the run's instances from the camera (their positions' box) */
                            float lo2 = 0, hi2 = 0;
                            for (int c = 0; c < 3; ++c) {
                                float a = (&off.x)[c] + run->lo[c], b = (&off.x)[c] + run->hi[c];
                                float near = a > 0 ? a : b < 0 ? -b : 0, farc = KLY_MAX(fabsf(a), fabsf(b));
                                lo2 += near * near, hi2 += farc * farc;
                            }
                            float dmin = sqrtf(lo2), dmax = sqrtf(hi2);
                            if (dmin <= far) {
                                if (stats) r->stats.foliage_instances += run->count - (uint32_t)((float)run->count * KLY_CLAMP(v->foliage_skip, 0.0f, 1.0f));
                                for (uint32_t l = 0; l < pass_lods; ++l) {
                                    float band_lo = l == 0 ? 0.0f : dist[l - 1] * (1.0f - 0.15f);
                                    float band_hi = l + 1 >= nlods ? far : dist[l];
                                    want[l] = dmax >= band_lo && dmin <= band_hi;
                                }
                            }
                        }
                    }
                    for (uint32_t l = 0; l < pass_lods; ++l) {
                        /* extend this level's pending draw with the run, or flush it */
                        if (want[l] && pend_count[l] && pend_first[l] + pend_count[l] == run->first) {
                            pend_count[l] += run->count;
                            continue;
                        }
                        if (pend_count[l]) {
                            FoliagePush fp = { .vertices = kly_rhi_buffer_bindless(rhi, mesh ? mesh->vb : r->shape_vb),
                                               .instances = kly_rhi_buffer_bindless(rhi, z->inst), .type = f,
                                               .skip = KLY_CLAMP(v->foliage_skip, 0.0f, 1.0f), .lod = l,
                                               .offset = { off.x, off.y, off.z }, .origin = { origin[0], origin[1] },
                                               .light_view = KLY_BINDLESS_NONE, .depth = KLY_BINDLESS_NONE,
                                               .textures = v->textures ? v->textures : KLY_BINDLESS_NONE };
                            DrawCmd c = { .foliage = true, .ib = mesh ? mesh->ib : r->shape_ib, .first_index = ranges[l].first,
                                          .index_count = ranges[l].count, .vertex_offset = ranges[l].base,
                                          .first_instance = pend_first[l], .instance_count = pend_count[l] };
                            memcpy(c.push, &fp, sizeof fp);
                            kly_vec_push(list, c);
                            if (stats) r->stats.foliage_draws++;
                        }
                        pend_count[l] = 0;
                        if (want[l]) pend_first[l] = run->first, pend_count[l] = run->count;
                    }
                }
            }
        }
    }
    return list;
}

/* The setup pass: one ViewData per view-projection and the materials. */
static SetupData setup_pass(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v, const KlyMat4 *vps,
                            uint32_t count) {
    SetupData sd;
    memset(&sd, 0, sizeof sd);
    sd.view_count = count;
    KlyVec3 sun = kly_v3_len2(v->sun_direction) > 0 ? kly_v3_norm(v->sun_direction) : kly_v3_norm(kly_v3(0.35f, 1.0f, 0.55f));
    KlyVec3 sc = kly_v3_len2(v->sun_color) > 0 ? v->sun_color : kly_v3(0.85f, 0.85f, 0.8f);
    KlyVec3 am = kly_v3_len2(v->ambient) > 0 ? v->ambient : kly_v3(0.25f, 0.25f, 0.3f);
    for (uint32_t i = 0; i < count; ++i) {
        memcpy(sd.views[i].vp, vps[i].m, sizeof sd.views[i].vp);
        memcpy(sd.views[i].sun_dir, &sun, sizeof sun);
        memcpy(sd.views[i].sun_color, &sc, sizeof sc);
        memcpy(sd.views[i].ambient, &am, sizeof am);
        sd.views[i].ambient[3] = v->time;
        sd.view_bufs[i] = kly_rg_buffer(g, "terrain view", &(KlyRgBufferDesc){ sizeof(ViewData) });
    }
    fill_materials(r, t, v, &sd.mats);
    sd.mat_buf = kly_rg_buffer(g, "terrain materials", &(KlyRgBufferDesc){ sizeof(Materials) });
    KlyRgPass sp = kly_rg_add_pass(g, "setup", KLY_QUEUE_GRAPHICS, exec_setup, &sd, sizeof sd);
    for (uint32_t i = 0; i < count; ++i) kly_rg_use_buffer(g, sp, sd.view_bufs[i], KLY_RHI_ACCESS_TRANSFER_WRITE);
    kly_rg_use_buffer(g, sp, sd.mat_buf, KLY_RHI_ACCESS_TRANSFER_WRITE);
    return sd;
}

static KlyRgPass draw_pass(KlyRenderGraph *g, const DrawData *dd) {
    KlyRgPass p = kly_rg_add_pass(g, dd->mode == MODE_SURFACE ? "surfaces" : dd->mode == MODE_VELOCITY ? "velocity" : "draw",
                                  KLY_QUEUE_GRAPHICS, exec_draw, dd, sizeof *dd);
    for (uint32_t i = 0; i < dd->view_count; ++i) kly_rg_use_buffer(g, p, dd->view_bufs[i], KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_buffer(g, p, dd->mat_buf, KLY_RHI_ACCESS_SHADER_READ);
    if (dd->offsets.id) kly_rg_use_buffer(g, p, dd->offsets, KLY_RHI_ACCESS_SHADER_READ);
    if (dd->prev_offsets.id) kly_rg_use_buffer(g, p, dd->prev_offsets, KLY_RHI_ACCESS_SHADER_READ);
    for (uint32_t i = 0; i < dd->view_count; ++i)
        if (dd->mat_views[i].id) kly_rg_use_buffer(g, p, dd->mat_views[i], KLY_RHI_ACCESS_SHADER_READ);
    for (int k = 0; k < 5; k++)
        if (dd->surface[k].id && dd->mode == MODE_LIT_BLEND) kly_rg_use_texture(g, p, dd->surface[k], KLY_RHI_ACCESS_SHADER_READ);
    return p;
}

/* ---- material layers' vertex offsets ---- */

typedef struct OffsetTile {
    uint32_t vertices, layer_consts, base, count;
    float offset[3];
} OffsetTile;

typedef struct OffsetData {
    KlyRgBuffer buf, view, prev_view;
    uint32_t frame;
    uint32_t layer_count, tile_count;
    KlyTerrainLayerMaterial layers[KLY_TERRAIN_MAX_LAYERS];
    uint32_t flags[KLY_TERRAIN_MAX_LAYERS]; /* draw flags: TERRAIN_STATIC_BAKED */
    OffsetTile tiles[]; /* flexible */
} OffsetData;

static void exec_offsets(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const OffsetData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    KlyBuffer b = kly_rg_get_buffer(ctx, d->buf);
    uint32_t bi = kly_rhi_buffer_bindless(rhi, b), view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view));
    kly_cmd_fill_buffer(cmd, b, 0, UINT64_MAX, 0);
    for (uint32_t li = 0; li < d->layer_count; ++li) {
        /* layers add up one after another (fixed order: deterministic sums) */
        KlyBarrier bar = { .buffer = b, .before = li ? KLY_RHI_ACCESS_COMPUTE_WRITE : KLY_RHI_ACCESS_TRANSFER_WRITE,
                           .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
        kly_cmd_barriers(cmd, &bar, 1);
        const KlyTerrainLayerMaterial *lm = &d->layers[li];
        kly_cmd_bind_pipeline(cmd, lm->offset_pipeline);
        for (uint32_t ti = 0; ti < d->tile_count; ++ti) {
            const OffsetTile *t = &d->tiles[ti];
            MaterialPush mp = { .view = view, .vertices = t->vertices, .instances = t->count, .materials = lm->materials,
                                .material = lm->material, .sampler = lm->sampler, .fade = 1.0f,
                                .draw_flags = lm->layer << 8 | d->flags[li],
                                .zone_offset = { t->offset[0], t->offset[1], t->offset[2] }, .frame = d->frame,
                                .prev_instances = KLY_BINDLESS_NONE, .prev_positions = bi, .depth = KLY_BINDLESS_NONE,
                                .textures = lm->textures, .morph = t->base, .attrs = KLY_BINDLESS_NONE, .layer = t->layer_consts,
                                .placements = KLY_BINDLESS_NONE, .placement = KLY_BINDLESS_NONE };
            kly_cmd_push_constants(cmd, &mp, sizeof mp, 0);
            kly_cmd_dispatch(cmd, (t->count + 63) / 64, 1, 1);
        }
    }
}

/* A layer's static offset is in the tile vertices (the CPU's, physics'
 * heights, kly/terrain.h): the GPU adds only the animated part. */
#define TERRAIN_STATIC_BAKED 16u
/* ... evaluated with the previous frame's inputs (motion vectors) */
#define TERRAIN_PREV_FRAME 64u

/* This frame's offsets of the terrain's material layers (computed by the
 * first call of the frame that lists offset layers), or 0. Layers whose
 * offset is all static are already in the vertices: no pass for them.
 * With `prev`: the same layers with the previous frame's inputs (time,
 * camera, eye, view; KlyTerrainView.prev_view_constants), for motion
 * vectors. */
static KlyRgBuffer frame_offsets(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v, bool prev) {
    uint64_t frame = kly_rhi_frame_index(r->rhi) + 1;
    OffsetCache *oc = &r->off[prev ? 1 : 0];
    if (oc->frame == frame && oc->terrain == t && oc->graph == g) return oc->rg;
    KlyTerrainLayerMaterial layers[KLY_TERRAIN_MAX_LAYERS];
    uint32_t flags[KLY_TERRAIN_MAX_LAYERS];
    uint32_t nl = 0, baked = kly_terrain_offsets_layers(kly_terrain_offsets(t));
    for (uint32_t i = 0; i < v->layer_material_count && nl < KLY_TERRAIN_MAX_LAYERS; ++i) {
        const KlyTerrainLayerMaterial *lm = &v->layer_materials[i];
        if (!lm->offset_pipeline.id || lm->layer >= kly_terrain_settings(t)->layer_count) continue;
        bool in_vertices = (baked >> lm->layer) & 1u;
        if (in_vertices && !lm->animated_offset) continue;
        flags[nl] = (in_vertices ? TERRAIN_STATIC_BAKED : 0) | (prev ? TERRAIN_PREV_FRAME : 0);
        layers[nl++] = *lm;
    }
    if (!nl || !v->view_constants.id || (prev && !v->prev_view_constants.id)) return (KlyRgBuffer){ 0 };
    uint32_t nt = 0;
    uint64_t total = 0;
    kly_vec_foreach(GpuTile, gt, &r->tiles) if (gt->terrain == t) nt++, total += gt->vertex_count;
    if (!nt) return (KlyRgBuffer){ 0 };
    if (total > oc->cap) { /* grows; the old buffer goes after the frames using it */
        if (oc->buf.id) kly_rhi_buffer_destroy(r->rhi, oc->buf);
        oc->cap = total + total / 2;
        oc->buf = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = oc->cap * 16, .usage = KLY_BUFFER_STORAGE,
                                                                   .name = prev ? "terrain vertex offsets (previous frame)"
                                                                                : "terrain vertex offsets" });
        if (!oc->buf.id) {
            oc->cap = 0;
            return (KlyRgBuffer){ 0 };
        }
    }
    size_t sz = sizeof(OffsetData) + sizeof(OffsetTile) * nt;
    OffsetData *d = kly_alloc(sz);
    memset(d, 0, sz);
    d->layer_count = nl;
    memcpy(d->layers, layers, sizeof(KlyTerrainLayerMaterial) * nl);
    memcpy(d->flags, flags, sizeof(uint32_t) * nl);
    d->frame = v->frame;
    kly_vec_foreach(GpuTile, gt, &r->tiles) if (gt->terrain == t) {
        KlyDVec3 o = kly_terrain_column_origin(t, gt->col);
        d->tiles[d->tile_count++] = (OffsetTile){ kly_rhi_buffer_bindless(r->rhi, gt->vb),
                                                  gt->layer_consts.id ? kly_rhi_buffer_bindless(r->rhi, gt->layer_consts) : KLY_BINDLESS_NONE,
                                                  gt->off_base, gt->vertex_count,
                                                  { (float)(o.x - v->camera.x), (float)(o.y - v->camera.y), (float)(o.z - v->camera.z) } };
    }
    /* last frame's draws read it in their vertex stages */
    d->buf = kly_rg_import_buffer(g, prev ? "terrain vertex offsets (previous frame)" : "terrain vertex offsets", oc->buf, 0,
                                  KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_SHADER_READ);
    d->view = v->view_constants;
    d->prev_view = prev ? v->prev_view_constants : (KlyRgBuffer){ 0 };
    KlyRgPass p = kly_rg_add_pass(g, prev ? "vertex offsets (previous frame)" : "vertex offsets", KLY_QUEUE_GRAPHICS,
                                  exec_offsets, d, sz);
    kly_rg_use_buffer(g, p, d->buf, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d->view, KLY_RHI_ACCESS_COMPUTE_READ);
    if (d->prev_view.id) kly_rg_use_buffer(g, p, d->prev_view, KLY_RHI_ACCESS_COMPUTE_READ);
    oc->frame = frame;
    oc->terrain = t;
    oc->graph = g;
    oc->rg = d->buf;
    kly_free(d);
    return oc->rg;
}

/* Foliage types drawn from models (bits). */
static uint32_t mesh_types(KlyTerrainRenderer *r, const KlyTerrain *t) {
    const KlyTerrainSettings *ts = kly_terrain_settings(t);
    uint32_t bits = 0;
    for (uint32_t f = 0; f < ts->foliage_count && f < 32; ++f)
        if (ts->foliage[f].mesh && mesh_of(r, t, f)) bits |= 1u << f;
    return bits;
}

void kly_terrain_render_add(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                            KlyRgTexture color, KlyRgTexture depth, const char *scope) {
    if (!r || !t || !color.id || !depth.id) return;
    FoliageSet *fs;
    bool any = sync(r, t, &fs);
    KlyMat4 vp = view_proj(v);
    const DrawVec *list = build_list(r, t, v, fs, vp, true, LIST_MAIN);
    if (!any) return; /* nothing to draw: no passes */
    const KlyTerrainLighting *l = v->lighting;
    kly_rg_push_scope(g, scope ? scope : "terrain");
    KlyTerrainView vv = *v;
    if (!vv.view_constants.id && l) vv.view_constants = l->view_constants;
    KlyRgBuffer offs = frame_offsets(g, r, t, &vv, false);
    SetupData sd = setup_pass(g, r, t, v, &vp, 1);
    DrawData dd = { .r = r, .mode = l ? MODE_LIT : MODE_PLAIN, .view_count = 1, .lists = { list }, .view_bufs = { sd.view_bufs[0] },
                    .mat_buf = sd.mat_buf, .light_view = l ? l->view_constants : (KlyRgBuffer){ 0 }, .frame = v->frame,
                    .offsets = offs };
    if (l) {
        /* layers with a ready material: left out of the terrain's own colours,
         * their surfaces blended in before the one lighting pass */
        for (uint32_t i = 0; i < v->layer_material_count && dd.layer_count < KLY_TERRAIN_MAX_LAYERS; ++i) {
            const KlyTerrainLayerMaterial *lm = &v->layer_materials[i];
            if (!lm->pipeline.id || lm->layer >= kly_terrain_settings(t)->layer_count) continue;
            dd.layers[dd.layer_count++] = *lm;
            memset(sd.mats.layer_color[lm->layer], 0, sizeof sd.mats.layer_color[lm->layer]);
            sd.mats.detail[lm->layer] = 0;
            sd.mats.layer_style[lm->layer] = 0;
        }
    }
    for (uint32_t i = 0; l && i < v->foliage_material_count; ++i) {
        const KlyFoliageMaterial *fm = &v->foliage_materials[i];
        if (fm->type < KLY_TERRAIN_MAX_FOLIAGE && fm->pipeline.id) dd.foliage_mats[fm->type] = *fm;
    }
    for (uint32_t f = 0; f < KLY_TERRAIN_MAX_FOLIAGE; ++f) dd.foliage_size[f] = sd.mats.types[f].color[3];
    dd.mesh_types = mesh_types(r, t);
    if (dd.layer_count) {
        const KlyRgTextureDesc *cd = kly_rg_texture_desc(g, color);
        uint32_t w = cd->width, h = cd->height;
        static const char *const names[5] = { "terrain surface base", "terrain surface normal", "terrain surface params",
                                              "terrain surface emission", "terrain surface toon" };
        for (int k = 0; k < 5; k++)
            dd.surface[k] = kly_rg_texture(g, names[k], &(KlyRgTextureDesc){
                .format = k < 4 ? KLY_TERRAIN_SURFACE_FORMAT : KLY_TERRAIN_SURFACE_SHARE_FORMAT, .width = w, .height = h });
        DrawData sdd = dd;
        sdd.mode = MODE_SURFACE;
        KlyRgPass sp = draw_pass(g, &sdd);
        kly_rg_use_buffer(g, sp, l->view_constants, KLY_RHI_ACCESS_SHADER_READ);
        static const float zero[4] = { 0, 0, 0, 0 };
        for (uint32_t k = 0; k < 5; k++) kly_rg_color(g, sp, k, dd.surface[k], KLY_LOAD_CLEAR, zero);
        kly_rg_depth(g, sp, depth, KLY_LOAD_LOAD, 0, false);
        dd.mode = MODE_LIT_BLEND;
    }
    KlyRgPass p = draw_pass(g, &dd);
    if (l) {
        const KlyRgBuffer bufs[] = { l->view_constants, l->lights, l->cluster_counts, l->cluster_indices, l->shadow_tiles };
        for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); ++i)
            if (bufs[i].id) kly_rg_use_buffer(g, p, bufs[i], KLY_RHI_ACCESS_SHADER_READ);
        const KlyRgTexture texs[] = { l->sun_shadows, l->local_shadows, l->ao };
        for (size_t i = 0; i < KLY_ARRAY_COUNT(texs); ++i)
            if (texs[i].id) kly_rg_use_texture(g, p, texs[i], KLY_RHI_ACCESS_SHADER_READ);
    }
    kly_rg_color(g, p, 0, color, KLY_LOAD_LOAD, NULL);
    kly_rg_depth(g, p, depth, KLY_LOAD_LOAD, 0, true);
    kly_rg_pop_scope(g);
}

/* Foliage materials that clip in depth and shadow passes. */
static uint32_t clipping_foliage(const KlyTerrain *t, const KlyTerrainView *v, DrawData *dd, bool shadow) {
    uint32_t n = 0;
    const KlyTerrainSettings *ts = kly_terrain_settings(t);
    for (uint32_t f = 0; f < ts->foliage_count && f < KLY_TERRAIN_MAX_FOLIAGE; ++f) dd->foliage_size[f] = ts->foliage[f].size;
    for (uint32_t i = 0; i < v->foliage_material_count; ++i) {
        const KlyFoliageMaterial *fm = &v->foliage_materials[i];
        if (fm->type >= KLY_TERRAIN_MAX_FOLIAGE || !(shadow ? fm->shadow_pipeline.id : fm->depth_pipeline.id)) continue;
        dd->foliage_mats[fm->type] = *fm;
        n++;
    }
    return n;
}

void kly_terrain_render_add_depth(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                                  KlyRgTexture depth, const char *scope) {
    if (!r || !t || !depth.id) return;
    FoliageSet *fs;
    if (!sync(r, t, &fs)) return;
    KlyMat4 vp = view_proj(v);
    const DrawVec *list = build_list(r, t, v, fs, vp, false, LIST_MAIN);
    kly_rg_push_scope(g, scope ? scope : "terrain depth");
    KlyRgBuffer offs = frame_offsets(g, r, t, v, false);
    SetupData sd = setup_pass(g, r, t, v, &vp, 1);
    DrawData dd = { .r = r, .mode = MODE_DEPTH, .view_count = 1, .lists = { list }, .view_bufs = { sd.view_bufs[0] },
                    .mat_buf = sd.mat_buf, .offsets = offs };
    clipping_foliage(t, v, &dd, false);
    dd.mesh_types = mesh_types(r, t);
    dd.mat_views[0] = v->view_constants; /* foliage: time and TAA (wind, dithering); clipping materials */
    KlyRgPass p = draw_pass(g, &dd);
    kly_rg_depth(g, p, depth, KLY_LOAD_LOAD, 0, true);
    kly_rg_pop_scope(g);
}

/* Shadow pipelines carry the caster bias as fixed state: rebuilt when it changes. */
static bool shadow_pipelines(KlyTerrainRenderer *r, float bias, float slope) {
    if (r->terrain_shadow.id && r->shadow_bias[0] == bias && r->shadow_bias[1] == slope) return true;
    if (r->terrain_shadow.id) kly_rhi_pipeline_destroy(r->rhi, r->terrain_shadow);
    if (r->foliage_shadow.id) kly_rhi_pipeline_destroy(r->rhi, r->foliage_shadow);
    r->terrain_shadow = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_terrain"), .fs = kly_shader_embedded("terrain.fs_terrain_depth"),
        .cull = KLY_CULL_NONE, .depth_compare = KLY_COMPARE_LESS, .depth_write = true, .depth_bias = bias,
        .depth_bias_slope = slope, .depth_format = r->depth_format, .name = "terrain shadow" });
    r->foliage_shadow = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("terrain.vs_foliage"), .fs = kly_shader_embedded("terrain.fs_foliage_depth"),
        .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS,
        .depth_write = true, .depth_bias = bias, .depth_bias_slope = slope, .depth_format = r->depth_format,
        .name = "foliage shadow" });
    r->shadow_bias[0] = bias;
    r->shadow_bias[1] = slope;
    return r->terrain_shadow.id && r->foliage_shadow.id;
}

void kly_terrain_render_add_shadows(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                                    const KlyTerrainShadowView *s, const char *scope) {
    if (!r || !t || !s || !s->atlas.id || !s->cascade_count) return;
    FoliageSet *fs;
    if (!sync(r, t, &fs) || !shadow_pipelines(r, s->depth_bias, s->depth_bias_slope)) return;
    uint32_t n = KLY_MIN(s->cascade_count, KLY_TERRAIN_SHADOW_VIEWS);
    DrawData dd = { .r = r, .mode = MODE_SHADOW, .view_count = n };
    for (uint32_t i = 0; i < n; ++i) {
        dd.lists[i] = build_list(r, t, v, fs, s->view_proj[i], false, LIST_SHADOW);
        dd.rects[i] = s->rect[i];
    }
    kly_rg_push_scope(g, scope ? scope : "terrain shadows");
    dd.offsets = frame_offsets(g, r, t, v, false);
    SetupData sd = setup_pass(g, r, t, v, s->view_proj, n);
    for (uint32_t i = 0; i < n; ++i) dd.view_bufs[i] = sd.view_bufs[i];
    dd.mat_buf = sd.mat_buf;
    clipping_foliage(t, v, &dd, true);
    dd.mesh_types = mesh_types(r, t);
    for (uint32_t i = 0; i < n; ++i) dd.mat_views[i] = s->view_constants[i];
    KlyRgPass p = draw_pass(g, &dd);
    kly_rg_depth(g, p, s->atlas, KLY_LOAD_LOAD, 0, true);
    kly_rg_pop_scope(g);
}

void kly_terrain_render_add_velocity(KlyRenderGraph *g, KlyTerrainRenderer *r, KlyTerrain *t, const KlyTerrainView *v,
                                     KlyRgTexture velocity, KlyRgTexture depth, const char *scope) {
    if (!r || !t || !velocity.id || !depth.id || !v->view_constants.id || !v->prev_view_constants.id) return;
    const KlyTerrainSettings *ts = kly_terrain_settings(t);
    bool chunks = false;
    for (uint32_t i = 0; i < v->layer_material_count; ++i) {
        const KlyTerrainLayerMaterial *lm = &v->layer_materials[i];
        chunks |= lm->offset_pipeline.id && lm->animated_offset && lm->layer < ts->layer_count;
    }
    DrawData dd = { .r = r, .mode = MODE_VELOCITY, .view_count = 1, .frame = v->frame, .depth = depth,
                    .light_view = v->view_constants };
    uint32_t moving = 0;
    for (uint32_t i = 0; i < v->foliage_material_count; ++i) {
        const KlyFoliageMaterial *fm = &v->foliage_materials[i];
        if (fm->type >= KLY_TERRAIN_MAX_FOLIAGE || fm->type >= ts->foliage_count || !fm->pipeline.id) continue;
        dd.foliage_mats[fm->type] = *fm;
        if (fm->velocity_pipeline.id) moving++;
    }
    /* the built-in drawing of every other type sways with the wind */
    KlyFoliageMaterial none = { 0 };
    for (uint32_t f = 0; f < ts->foliage_count && f < KLY_TERRAIN_MAX_FOLIAGE; ++f) {
        bool material = dd.foliage_mats[f].pipeline.id && !(ts->foliage[f].mesh && mesh_of(r, t, f));
        if (material || ts->wind.strength <= 0 || kly_foliage_type_wind(&ts->foliage[f]) <= 0) continue;
        dd.foliage_mats[f] = none;
        dd.sway_types |= 1u << f;
        moving++;
    }
    if (dd.sway_types && !r->foliage_velocity.id) {
        r->foliage_velocity = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
            .vs = kly_shader_embedded("terrain.vs_foliage_velocity"), .fs = kly_shader_embedded("terrain.fs_foliage_velocity"),
            .cull = KLY_CULL_BACK, .color_count = 1, .color_formats = { KLY_FORMAT_RG16_FLOAT }, .name = "foliage velocity" });
        if (!r->foliage_velocity.id) {
            kly_log_error("terrain: foliage velocity pipeline failed");
            for (uint32_t f = 0; f < KLY_TERRAIN_MAX_FOLIAGE; ++f) moving -= (dd.sway_types >> f) & 1u;
            dd.sway_types = 0;
        }
    }
    if (!chunks && !moving) return; /* nothing moves on its own: camera motion from depth is exact */
    FoliageSet *fs;
    if (!sync(r, t, &fs)) return;
    if (chunks && !r->terrain_velocity.id) {
        r->terrain_velocity = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
            .vs = kly_shader_embedded("terrain.vs_terrain_velocity"), .fs = kly_shader_embedded("terrain.fs_terrain_velocity"),
            .cull = KLY_CULL_BACK, .color_count = 1, .color_formats = { KLY_FORMAT_RG16_FLOAT }, .name = "terrain velocity" });
        if (!r->terrain_velocity.id) {
            kly_log_error("terrain: velocity pipeline failed");
            chunks = false;
            if (!moving) return;
        }
    }
    KlyMat4 vp = view_proj(v);
    dd.lists[0] = build_list(r, t, v, fs, vp, false, LIST_VELOCITY);
    dd.chunks = chunks;
    for (uint32_t f = 0; f < ts->foliage_count && f < KLY_TERRAIN_MAX_FOLIAGE; ++f) dd.foliage_size[f] = ts->foliage[f].size;
    kly_rg_push_scope(g, scope ? scope : "terrain velocity");
    if (chunks) {
        dd.offsets = frame_offsets(g, r, t, v, false);
        dd.prev_offsets = frame_offsets(g, r, t, v, true);
    }
    SetupData sd = setup_pass(g, r, t, v, &vp, 1);
    dd.view_bufs[0] = sd.view_bufs[0];
    dd.mat_buf = sd.mat_buf;
    KlyRgPass p = draw_pass(g, &dd);
    kly_rg_use_buffer(g, p, v->view_constants, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_buffer(g, p, v->prev_view_constants, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, velocity, KLY_LOAD_LOAD, NULL);
    kly_rg_pop_scope(g);
}
