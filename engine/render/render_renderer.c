/* Renderer objects: pipelines (mesh variants created on first use),
 * settings, zone upload, view histories, the single-zone culling and HiZ
 * building blocks, and the world-shift composite. View subgraphs are in
 * render_frame.c, post-processing in render_post.c. */
#include "render_internal.h"

#include "kly/material.h"
#include "kly/settings.h"

#include <math.h>
#include <stdio.h>

typedef struct HizPush {
    uint32_t src_texture, src_image, dst_image, first;
    uint32_t src_w, src_h, dst_w, dst_h;
} HizPush;

typedef struct ShiftPush {
    uint32_t from_color, to_color, from_depth, to_depth;
    uint32_t effect;
    float t;
    float center[2];
    uint32_t width, height;
    uint32_t sampler; /* linear clamp (custom composites sample by uv) */
    uint32_t pad;
    float params[4];
    float from_post[4], to_post[4]; /* rgb tint multiplier, a desaturation */
    float distortion[4];            /* x from, y to: ripple amplitude in uv */
} ShiftPush;
_Static_assert(sizeof(ShiftPush) == 112, "layout shared with shaders/shift.slang");

/* ---- Pipelines ------------------------------------------------------------------- */

uint32_t render_pipe_key(uint32_t group_key, bool dither) {
    uint32_t k = group_key & (PK_DOUBLE_SIDED | PK_ALPHA_MASK | PK_BLEND);
    if (group_key & KLY_RENDER_GROUP_FLIP_WINDING) k |= PK_FLIP;
    if (dither) k |= PK_DITHER;
    return k;
}

uint32_t render_shadow_resolution(uint32_t quality) {
    static const uint32_t res[5] = { 0, 512, 1024, 1024, 2048 };
    return res[KLY_MIN(quality, 4u)];
}

uint32_t render_shadow_taps(uint32_t quality) {
    static const uint32_t taps[5] = { 0, 1, 2, 3, 3 };
    return taps[KLY_MIN(quality, 4u)];
}

/* Coarser maps need more bias against acne. */
void render_shadow_bias(uint32_t quality, float *constant, float *slope) {
    static const float c[5] = { 0, 2.0f, 1.5f, 1.25f, 1.0f }, s[5] = { 0, 3.0f, 2.5f, 2.0f, 1.75f };
    *constant = c[KLY_MIN(quality, 4u)];
    *slope = s[KLY_MIN(quality, 4u)];
}

/* A mesh pass pipeline from the built-in shaders (sh NULL) or a
 * shader-graph material's module (its contract entry points). */
static KlyPipeline build_mesh_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key, const RenderMatShader *sh) {
    bool ds = key & PK_DOUBLE_SIDED, mask = key & PK_ALPHA_MASK, blend = key & PK_BLEND, dither = key & PK_DITHER;
    KlyShaderDesc mod = { 0 };
    if (sh) mod = (KlyShaderDesc){ sh->spirv, sh->size, "vs_main" };
#define STAGE(builtin, entry) (sh ? (KlyShaderDesc){ mod.code, mod.size, entry } : kly_shader_embedded(builtin))
    KlyGraphicsPipelineDesc d = {
        .vs = STAGE("forward.vs_main", "vs_main"),
        .cull = ds ? KLY_CULL_NONE : KLY_CULL_BACK,
        .front_face = (key & PK_FLIP) ? KLY_FRONT_CW : KLY_FRONT_CCW,
        .depth_format = r->depth_format,
    };
    char name[128];
    static const char *kinds[RP_COUNT] = { "depth", "basic", "pbr", "shadow", "mask", "velocity" };
    snprintf(name, sizeof name, "%s%s%s/%s%s%s%s%s", sh ? sh->name : "", sh ? ":" : "", kinds[kind], ds ? "ds" : "",
             mask ? "+mask" : "", blend ? "+blend" : "", (key & PK_FLIP) ? "+flip" : "", dither ? "+dither" : "");
    d.name = name;
    switch (kind) {
    case RP_MASK: /* selection mask: every face, no depth attachment */
        d.fs = STAGE("forward.fs_mask", "fs_mask");
        d.cull = KLY_CULL_NONE;
        d.depth_format = KLY_FORMAT_UNDEFINED;
        d.color_count = 1;
        d.color_formats[0] = KLY_FORMAT_RGBA8_UNORM;
        break;
    case RP_VELOCITY: /* moving zones' motion vectors; visibility is tested against the depth in the shader */
        d.vs = STAGE("forward.vs_velocity", "vs_velocity");
        d.fs = STAGE("forward.fs_velocity", "fs_velocity");
        d.depth_format = KLY_FORMAT_UNDEFINED;
        d.color_count = 1;
        d.color_formats[0] = RENDER_VELOCITY_FORMAT;
        break;
    case RP_DEPTH:
    case RP_SHADOW:
        d.depth_compare = KLY_COMPARE_LESS;
        d.depth_write = true;
        if (mask || dither) d.fs = STAGE("forward.fs_depth", "fs_depth");
        if (kind == RP_SHADOW) {
            d.cull = KLY_CULL_NONE; /* both faces cast */
            render_shadow_bias(KLY_MAX(r->settings.shadow_quality, 1u), &d.depth_bias, &d.depth_bias_slope);
        }
        break;
    default:
        d.fs = kind == RP_BASIC ? STAGE("forward.fs_main", "fs_basic") : STAGE("pbr.fs_pbr", "fs_lit");
        d.depth_compare = KLY_COMPARE_LESS_EQUAL; /* same vertex shader as the pre-pass */
        d.color_count = 1;
        d.color_formats[0] = kind == RP_BASIC ? r->color_format : RENDER_HDR_FORMAT;
        d.blend[0] = blend ? KLY_BLEND_ALPHA : KLY_BLEND_OPAQUE;
        break;
    }
#undef STAGE
    KlyPipeline p = kly_rhi_graphics_pipeline_create(r->rhi, &d);
    if (!p.id) kly_log_error("render: pipeline %s failed", name);
    return p;
}

KlyPipeline render_mesh_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key) {
    KLY_ASSERT(kind < RP_COUNT && key < PK_COUNT);
    if (!r->mesh[kind][key].id) r->mesh[kind][key] = build_mesh_pipeline(r, kind, key, NULL);
    return r->mesh[kind][key];
}

KlyPipeline render_draw_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key, uint32_t shader) {
    KLY_ASSERT(kind < RP_COUNT && key < PK_COUNT);
    if (shader && shader <= r->mat_shaders.len) {
        RenderMatShader *s = &r->mat_shaders.data[shader - 1];
        if (s->spirv && !s->failed) {
            if (!s->pipes[kind][key].id) {
                s->pipes[kind][key] = build_mesh_pipeline(r, kind, key, s);
                /* one failed variant sends every pass of the shader back to the
                 * built-in one, so depth and colour passes always agree */
                if (!s->pipes[kind][key].id) s->failed = true;
            }
            if (!s->failed) return s->pipes[kind][key];
        }
    }
    return render_mesh_pipeline(r, kind, key);
}

static void mat_shader_drop_pipelines(KlyRenderer *r, RenderMatShader *s) {
    kly_rhi_pipeline_destroy(r->rhi, s->terrain_layer);
    kly_rhi_pipeline_destroy(r->rhi, s->terrain_offset);
    kly_rhi_pipeline_destroy(r->rhi, s->foliage);
    kly_rhi_pipeline_destroy(r->rhi, s->foliage_depth[0]);
    kly_rhi_pipeline_destroy(r->rhi, s->foliage_depth[1]);
    s->foliage_depth[0] = s->foliage_depth[1] = (KlyPipeline){ 0 };
    kly_rhi_pipeline_destroy(r->rhi, s->foliage_velocity);
    s->foliage_velocity = (KlyPipeline){ 0 };
    kly_rhi_pipeline_destroy(r->rhi, s->bake);
    s->terrain_layer = s->terrain_offset = s->foliage = s->bake = (KlyPipeline){ 0 };
    for (uint32_t k = 0; k < RP_COUNT; k++)
        for (uint32_t v = 0; v < PK_COUNT; v++) {
            kly_rhi_pipeline_destroy(r->rhi, s->pipes[k][v]); /* deferred: frames in flight keep them */
            s->pipes[k][v] = (KlyPipeline){ 0 };
        }
}

void render_material_shaders_reset_kind(KlyRenderer *r, uint32_t kind) {
    kly_vec_foreach(RenderMatShader, s, &r->mat_shaders) {
        if (kind == RP_SHADOW) { /* the caster bias is fixed state */
            kly_rhi_pipeline_destroy(r->rhi, s->foliage_depth[1]);
            s->foliage_depth[1] = (KlyPipeline){ 0 };
        }
        for (uint32_t v = 0; v < PK_COUNT; v++) {
            kly_rhi_pipeline_destroy(r->rhi, s->pipes[kind][v]);
            s->pipes[kind][v] = (KlyPipeline){ 0 };
        }
    }
}

void render_material_shaders_destroy(KlyRenderer *r) {
    kly_vec_foreach(RenderMatShader, s, &r->mat_shaders) {
        mat_shader_drop_pipelines(r, s);
        kly_free(s->spirv);
    }
    kly_vec_free(&r->mat_shaders);
}

uint32_t kly_renderer_material_shader_find(const KlyRenderer *r, uint64_t key) {
    for (uint32_t i = 0; i < r->mat_shaders.len; i++)
        if (r->mat_shaders.data[i].key == key) return i + 1;
    return 0;
}

uint32_t kly_renderer_material_shader_set(KlyRenderer *r, uint64_t key, const KlyMaterialShaderDesc *desc) {
    uint32_t h = kly_renderer_material_shader_find(r, key);
    if (!h) {
        kly_vec_push(&r->mat_shaders, ((RenderMatShader){ .key = key }));
        h = r->mat_shaders.len;
    }
    RenderMatShader *s = &r->mat_shaders.data[h - 1];
    mat_shader_drop_pipelines(r, s);
    kly_free(s->spirv);
    s->spirv = NULL;
    s->size = 0;
    s->tag = 0;
    s->failed = false;
    s->revision++;
    snprintf(s->name, sizeof s->name, "%s", desc && desc->name ? desc->name : "material");
    s->flags = desc ? desc->flags : 0;
    if (!desc || !desc->spirv || desc->size < 20 || desc->size % 4) return h;
    s->spirv = kly_alloc(desc->size);
    memcpy(s->spirv, desc->spirv, desc->size);
    s->size = desc->size;
    s->tag = desc->tag ? desc->tag : kly_hash_bytes(desc->spirv, desc->size, 0x6d6174ull);
    /* the common variant now, so a broken module is caught here */
    if (!render_draw_pipeline(r, RP_PBR, 0, h).id || s->failed)
        kly_log_error("render: material shader \"%s\" does not build; its materials use the built-in shader", s->name);
    return h;
}

void kly_renderer_material_shader_clear(KlyRenderer *r, uint64_t key) {
    uint32_t h = kly_renderer_material_shader_find(r, key);
    if (!h) return;
    RenderMatShader *s = &r->mat_shaders.data[h - 1];
    mat_shader_drop_pipelines(r, s);
    kly_free(s->spirv);
    s->spirv = NULL;
    s->size = 0;
    s->tag = 0;
    s->failed = false;
    s->revision++;
}

static RenderGpuMaterial gpu_material(const KlyRenderer *r, const KlyMaterialDesc *d);

/* KLY_TERRAIN_SURFACE_FORMAT (kly/terrain_render.h, whose ECS headers don't
 * share a translation unit with the RHI's) */
#define TERRAIN_SURFACE KLY_FORMAT_RGBA16_FLOAT
#define TERRAIN_SURFACE_SHARE KLY_FORMAT_R16_FLOAT /* KLY_TERRAIN_SURFACE_SHARE_FORMAT: the toon share */

KlyPipeline kly_renderer_terrain_layer_pipeline(KlyRenderer *r, uint32_t handle) {
    if (!r || !handle || handle > r->mat_shaders.len) return (KlyPipeline){ 0 };
    RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    if (!s->spirv || s->failed) return (KlyPipeline){ 0 };
    if (!s->terrain_layer.id) {
        char name[96];
        snprintf(name, sizeof name, "%s:terrain layer", s->name);
        /* the surface weighted by the layer's splat share, added into the
         * terrain's four surface targets (kly/terrain_render.h); depth from
         * the terrain's pre-pass (same positions) */
        s->terrain_layer = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
            .vs = { s->spirv, s->size, "vs_terrain_layer" }, .fs = { s->spirv, s->size, "fs_terrain_surface" },
            .cull = KLY_CULL_BACK, .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = false, .color_count = 5,
            .color_formats = { TERRAIN_SURFACE, TERRAIN_SURFACE, TERRAIN_SURFACE,
                               TERRAIN_SURFACE, TERRAIN_SURFACE_SHARE },
            .blend = { KLY_BLEND_ADDITIVE, KLY_BLEND_ADDITIVE, KLY_BLEND_ADDITIVE, KLY_BLEND_ADDITIVE, KLY_BLEND_ADDITIVE },
            .depth_format = r->depth_format, .name = name });
        if (!s->terrain_layer.id) kly_log_error("render: terrain-layer pipeline of \"%s\" failed", s->name);
    }
    return s->terrain_layer;
}

KlyPipeline kly_renderer_foliage_pipeline(KlyRenderer *r, uint32_t handle) {
    if (!r || !handle || handle > r->mat_shaders.len) return (KlyPipeline){ 0 };
    RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    if (!s->spirv || s->failed) return (KlyPipeline){ 0 };
    if (!s->foliage.id) {
        char name[96];
        snprintf(name, sizeof name, "%s:foliage", s->name);
        /* front faces: thin shapes carry a triangle per side (kly_foliage_shape_mesh),
         * and a card's far-side triangle must not cover its near side; depth
         * from the terrain's pre-pass (same positions), written for what follows */
        s->foliage = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
            .vs = { s->spirv, s->size, "vs_foliage" }, .fs = { s->spirv, s->size, "fs_lit" }, .cull = KLY_CULL_BACK,
            .depth_compare = KLY_COMPARE_LESS_EQUAL, .depth_write = true, .color_count = 1,
            .color_formats = { RENDER_HDR_FORMAT }, .depth_format = r->depth_format, .name = name });
        if (!s->foliage.id) kly_log_error("render: foliage pipeline of \"%s\" failed", s->name);
    }
    return s->foliage;
}

KlyPipeline kly_renderer_foliage_depth_pipeline(KlyRenderer *r, uint32_t handle, bool shadow) {
    if (!r || !handle || handle > r->mat_shaders.len) return (KlyPipeline){ 0 };
    RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    /* the plain shapes do for an opaque material that doesn't move them */
    uint32_t own = KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_ALPHA_BLEND | KLY_RENDER_MATERIAL_ALPHA_DITHER |
                   KLY_MATERIAL_SHADER_VERTEX_OFFSET;
    if (!s->spirv || s->failed || !(s->flags & own)) return (KlyPipeline){ 0 };
    KlyPipeline *p = &s->foliage_depth[shadow ? 1 : 0];
    if (!p->id) {
        char name[96];
        snprintf(name, sizeof name, "%s:foliage %s", s->name, shadow ? "shadow" : "depth");
        KlyGraphicsPipelineDesc d = { .vs = { s->spirv, s->size, "vs_foliage" }, .fs = { s->spirv, s->size, "fs_depth" },
                                      .cull = KLY_CULL_NONE, .depth_compare = KLY_COMPARE_LESS, .depth_write = true,
                                      .depth_format = r->depth_format, .name = name };
        if (shadow) render_shadow_bias(KLY_MAX(r->settings.shadow_quality, 1u), &d.depth_bias, &d.depth_bias_slope);
        *p = kly_rhi_graphics_pipeline_create(r->rhi, &d);
        if (!p->id) kly_log_error("render: foliage %s pipeline of \"%s\" failed", shadow ? "shadow" : "depth", s->name);
    }
    return *p;
}

KlyPipeline kly_renderer_foliage_velocity_pipeline(KlyRenderer *r, uint32_t handle) {
    if (!r || !handle || handle > r->mat_shaders.len) return (KlyPipeline){ 0 };
    RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    /* every material's foliage sways in the terrain's wind */
    if (!s->spirv || s->failed) return (KlyPipeline){ 0 };
    if (!s->foliage_velocity.id) {
        char name[96];
        snprintf(name, sizeof name, "%s:foliage velocity", s->name);
        s->foliage_velocity = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
            .vs = { s->spirv, s->size, "vs_foliage_velocity" }, .fs = { s->spirv, s->size, "fs_velocity" },
            .cull = KLY_CULL_NONE, .color_count = 1, .color_formats = { RENDER_VELOCITY_FORMAT }, .name = name });
        if (!s->foliage_velocity.id) kly_log_error("render: foliage velocity pipeline of \"%s\" failed", s->name);
    }
    return s->foliage_velocity;
}

KlyPipeline kly_renderer_terrain_offset_pipeline(KlyRenderer *r, uint32_t handle) {
    if (!r || !handle || handle > r->mat_shaders.len) return (KlyPipeline){ 0 };
    RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    if (!s->spirv || s->failed || !(s->flags & KLY_MATERIAL_SHADER_VERTEX_OFFSET)) return (KlyPipeline){ 0 };
    if (!s->terrain_offset.id) {
        char name[96];
        snprintf(name, sizeof name, "%s:terrain offset", s->name);
        s->terrain_offset = kly_rhi_compute_pipeline_create(r->rhi, &(KlyComputePipelineDesc){
            .cs = { s->spirv, s->size, "cs_terrain_offset" }, .name = name });
        if (!s->terrain_offset.id) kly_log_error("render: terrain-offset pipeline of \"%s\" failed", s->name);
    }
    return s->terrain_offset;
}

/* Parameter blocks still waiting for a zone: uploaded now. */
void render_params_flush(KlyRenderer *r) {
    for (uint32_t i = 0; i < r->pending_params.len; i++) {
        struct PendingParams *p = &r->pending_params.data[i];
        kly_rhi_upload_buffer_now(r->rhi, p->buffer, 0, p->words, (uint64_t)p->count * 4);
        kly_free(p->words);
    }
    kly_vec_clear(&r->pending_params);
}

static void stage_copy(ZoneStaging *s, KlyBuffer dst, const void *data, uint64_t size) {
    uint64_t at = KLY_ALIGN_UP((uint64_t)s->bytes.len, 16ull);
    kly_vec_resize(&s->bytes, (uint32_t)(at + size));
    memcpy(s->bytes.data + at, data, (size_t)size);
    kly_vec_push(&s->copies, ((ZoneCopy){ dst, at, size }));
}

/* A table in the GPU layout; async: staged with the parameter blocks still
 * waiting (drawn once resident), else uploaded at once with them. */
static KlyBuffer material_table(KlyRenderer *r, const KlyMaterialDesc *materials, uint32_t count, bool async) {
    RenderGpuMaterial *mats = KLY_NEW_ARRAY(RenderGpuMaterial, count ? count : 1);
    for (uint32_t m = 0; m < count; m++) mats[m] = gpu_material(r, &materials[m]);
    uint64_t size = sizeof(RenderGpuMaterial) * (count ? count : 1);
    KlyBuffer b = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = size, .usage = KLY_BUFFER_STORAGE, .name = "material table" });
    if (async && b.id) {
        if (!r->table_staged) r->table_staged = KLY_NEW(ZoneStaging);
        for (uint32_t i = 0; i < r->pending_params.len; i++) {
            struct PendingParams *p = &r->pending_params.data[i];
            stage_copy(r->table_staged, p->buffer, p->words, (uint64_t)p->count * 4);
            kly_free(p->words);
        }
        kly_vec_clear(&r->pending_params);
        stage_copy(r->table_staged, b, mats, size);
        kly_vec_push(&r->table_uploads, ((struct TableUpload){ .table = b }));
    } else {
        render_params_flush(r); /* drawn whenever its user says: its blocks first */
        if (b.id) kly_rhi_upload_buffer_now(r->rhi, b, 0, mats, size);
    }
    kly_free(mats);
    return b;
}

KlyBuffer kly_renderer_material_table(KlyRenderer *r, const KlyMaterialDesc *materials, uint32_t count) {
    return material_table(r, materials, count, r->async_uploads);
}

void kly_renderer_material_buffer_destroy(KlyRenderer *r, KlyBuffer b) {
    if (!r || !b.id) return;
    /* copies not submitted yet must not reach a destroyed buffer */
    if (r->table_staged)
        for (uint32_t i = 0; i < r->table_staged->copies.len;) {
            if (r->table_staged->copies.data[i].dst.id == b.id) kly_vec_remove_at(&r->table_staged->copies, i);
            else i++;
        }
    for (uint32_t i = 0; i < r->pending_params.len;) {
        if (r->pending_params.data[i].buffer.id == b.id) {
            kly_free(r->pending_params.data[i].words);
            kly_vec_remove_at(&r->pending_params, i);
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < r->table_uploads.len; i++) {
        if (r->table_uploads.data[i].table.id != b.id) continue;
        kly_vec_remove_at(&r->table_uploads, i);
        break;
    }
    kly_rhi_buffer_destroy(r->rhi, b); /* deferred past the GPU's use of it */
}

static void zone_uploads_submit(KlyRenderer *r);

static struct TableUpload *table_upload(KlyRenderer *r, KlyBuffer table) {
    kly_vec_foreach(struct TableUpload, t, &r->table_uploads) if (t->table.id == table.id) return t;
    return NULL;
}

bool kly_renderer_material_table_ready(KlyRenderer *r, KlyBuffer table, KlyRenderGraph *g) {
    if (!r || !table.id) return false;
    struct TableUpload *t = table_upload(r, table);
    if (!t) return true; /* blocking, or resident for frames */
    if (!g) return t->done_frame != 0;
    /* drawn this frame: its copy is submitted now if it wasn't (ahead of
     * the graph, same queue) and the graph waits for it on the GPU */
    if (!t->sync.value) zone_uploads_submit(r);
    t = table_upload(r, table);
    if (!t || !t->sync.value) return false;
    kly_rg_wait(g, t->sync);
    return true;
}

/* Once per frame: tables whose copies have finished become drawable for
 * the whole frame; old entries and finished staging buffers go. */
static void table_uploads_update(KlyRenderer *r, uint64_t frame, bool waited) {
    for (uint32_t i = 0; i < r->table_uploads.len;) {
        struct TableUpload *t = &r->table_uploads.data[i];
        if (t->sync.value && !t->done_frame && (waited || kly_rhi_sync_done(r->rhi, t->sync))) t->done_frame = frame;
        if (t->done_frame && frame > t->done_frame + KLY_MAX_FRAMES_IN_FLIGHT + 1) kly_vec_remove_at(&r->table_uploads, i);
        else i++;
    }
    for (uint32_t i = 0; i < r->table_stagings.len;) {
        struct TableStaging *st = &r->table_stagings.data[i];
        if (waited || kly_rhi_sync_done(r->rhi, st->sync)) {
            kly_rhi_buffer_destroy(r->rhi, st->buffer);
            kly_vec_remove_at(&r->table_stagings, i);
        } else {
            i++;
        }
    }
}

uint32_t kly_renderer_draw_sampler(const KlyRenderer *r) { return kly_rhi_sampler_bindless(r->rhi, r->linear); }
uint32_t kly_renderer_residency_table(const KlyRenderer *r) { return render_stream_table(r); }

bool render_shader_animated(const KlyRenderer *r, uint32_t handle) {
    if (!handle || handle > r->mat_shaders.len) return false;
    const RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    return s->spirv && !s->failed && (s->flags & KLY_MATERIAL_SHADER_VERTEX_OFFSET) && (s->flags & KLY_MATERIAL_SHADER_USES_TIME);
}

bool kly_renderer_material_shader_ready(const KlyRenderer *r, uint32_t handle) {
    if (!handle || handle > r->mat_shaders.len) return false;
    const RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    return s->spirv && !s->failed;
}

uint32_t kly_renderer_material_shader_flags(const KlyRenderer *r, uint32_t handle) {
    return handle && handle <= r->mat_shaders.len ? r->mat_shaders.data[handle - 1].flags : 0;
}

uint64_t kly_renderer_material_shader_tag(const KlyRenderer *r, uint32_t handle) {
    return handle && handle <= r->mat_shaders.len ? r->mat_shaders.data[handle - 1].tag : 0;
}

uint32_t kly_renderer_material_shader_revision(const KlyRenderer *r, uint32_t handle) {
    return handle && handle <= r->mat_shaders.len ? r->mat_shaders.data[handle - 1].revision : 0;
}

KlyBuffer kly_renderer_material_params_create(KlyRenderer *r, const uint32_t *words, uint32_t count) {
    KlyBuffer b = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)KLY_MAX(count, 4u) * 4,
                                                                  .usage = KLY_BUFFER_STORAGE, .name = "material params" });
    if (!b.id || !words || !count) return b;
    if (r->async_uploads) { /* with the next zone's copies (or at once, see pending_params) */
        uint32_t *copy = KLY_NEW_ARRAY(uint32_t, count);
        memcpy(copy, words, (size_t)count * 4);
        kly_vec_push(&r->pending_params, ((struct PendingParams){ b, copy, count }));
    } else {
        kly_rhi_upload_buffer_now(r->rhi, b, 0, words, (uint64_t)count * 4);
    }
    return b;
}

uint32_t kly_renderer_material_sampler(const KlyRenderer *r, uint32_t which) {
    if (which >= KLY_MATERIAL_SAMPLER_COUNT) return KLY_BINDLESS_NONE;
    return kly_rhi_sampler_bindless(r->rhi, which == KLY_MATERIAL_SAMPLER_LINEAR_REPEAT ? r->linear : r->mat_samplers[which]);
}

/* Fixed samplers of the table (linear repeat is the material sampler,
 * DrawPush.sampler, which follows render.anisotropy). */
static bool material_samplers_create(KlyRenderer *r) {
    static const struct { KlyFilter f; KlyAddress a; } kinds[KLY_MATERIAL_SAMPLER_COUNT] = {
        { KLY_FILTER_LINEAR, KLY_ADDRESS_REPEAT }, { KLY_FILTER_LINEAR, KLY_ADDRESS_CLAMP },
        { KLY_FILTER_LINEAR, KLY_ADDRESS_MIRROR }, { KLY_FILTER_NEAREST, KLY_ADDRESS_REPEAT },
        { KLY_FILTER_NEAREST, KLY_ADDRESS_CLAMP }, { KLY_FILTER_NEAREST, KLY_ADDRESS_MIRROR },
    };
    uint32_t table[8] = { 0 };
    for (uint32_t i = 1; i < KLY_MATERIAL_SAMPLER_COUNT; i++) {
        r->mat_samplers[i] = kly_rhi_sampler_create(r->rhi, &(KlySamplerDesc){
            .min_filter = kinds[i].f, .mag_filter = kinds[i].f, .mip_filter = kinds[i].f, .address_u = kinds[i].a,
            .address_v = kinds[i].a, .address_w = kinds[i].a, .name = "material sampler" });
        if (!r->mat_samplers[i].id) return false;
        table[i] = kly_rhi_sampler_bindless(r->rhi, r->mat_samplers[i]);
    }
    r->sampler_table = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = sizeof table, .usage = KLY_BUFFER_STORAGE,
                                                                       .name = "material sampler table" });
    if (!r->sampler_table.id) return false;
    kly_rhi_upload_buffer_now(r->rhi, r->sampler_table, 0, table, sizeof table);
    return true;
}

static KlyPipeline fullscreen(KlyRenderer *r, const char *vs, const char *fs, KlyFormat fmt, KlyBlend blend, bool depth,
                              const char *name) {
    KlyGraphicsPipelineDesc d = {
        .vs = kly_shader_embedded(vs),
        .fs = kly_shader_embedded(fs),
        .color_count = 1,
        .color_formats = { fmt },
        .blend = { blend },
        .name = name,
    };
    if (depth) {
        d.depth_compare = KLY_COMPARE_LESS_EQUAL;
        d.depth_format = r->depth_format;
    }
    return kly_rhi_graphics_pipeline_create(r->rhi, &d);
}

static KlySampler material_sampler(KlyRenderer *r) {
    float aniso = (float)KLY_MAX(r->settings.anisotropy, 1u);
    return kly_rhi_sampler_create(r->rhi, &(KlySamplerDesc){ .max_anisotropy = aniso, .name = "material" });
}

/* ---- Create / destroy ---------------------------------------------------------------- */

KlyRenderer *kly_renderer_create(KlyRhi *rhi, const KlyRendererDesc *desc) {
    KlyRenderer *r = KLY_NEW(KlyRenderer);
    r->rhi = rhi;
    r->color_format = desc && desc->color_format ? desc->color_format : KLY_FORMAT_RGBA8_UNORM;
    r->depth_format = desc && desc->depth_format ? desc->depth_format : KLY_FORMAT_D32_FLOAT;
    kly_render_settings_default(&r->settings);
    r->streaming = desc && desc->texture_streaming;
    r->texture_budget = desc && desc->texture_budget ? desc->texture_budget : 512ull << 20;
    r->upload_budget = desc && desc->upload_budget ? desc->upload_budget : 8ull << 20;
    r->loaders_wanted = desc && desc->texture_loaders ? KLY_MIN(desc->texture_loaders, RENDER_MAX_LOADERS)
                                                      : KLY_CLAMP(kly_cpu_count() / 2, 1u, 4u);
    r->bc_native = kly_rhi_format_supported(rhi, KLY_FORMAT_BC1_RGBA_UNORM, KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST);
    r->cull = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("cull.cs_cull"), .name = "cull" });
    r->cull_count = kly_rhi_compute_pipeline_create(
        rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("cull.cs_compact_count"), .name = "cull count" });
    r->cull_compact = kly_rhi_compute_pipeline_create(
        rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("cull.cs_compact"), .name = "cull compact" });
    r->hiz = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("hiz.cs_hiz"), .name = "hiz" });
    r->clusters = kly_rhi_compute_pipeline_create(
        rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("clusters.cs_clusters"), .name = "light clusters" });
    r->shift = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("shift.vs_fullscreen"), .fs = kly_shader_embedded("shift.fs_composite"),
        .color_count = 1, .color_formats = { r->color_format }, .name = "shift composite" });
    r->sky = fullscreen(r, "post.vs_far", "post.fs_sky", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, true, "sky");
    r->taa = fullscreen(r, "post.vs_fullscreen", "post.fs_taa", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, false, "taa");
    r->bloom_down = fullscreen(r, "post.vs_fullscreen", "post.fs_bloom_down", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, false, "bloom down");
    r->bloom_up = fullscreen(r, "post.vs_fullscreen", "post.fs_bloom_up", RENDER_HDR_FORMAT, KLY_BLEND_ADDITIVE, false, "bloom up");
    r->tonemap = fullscreen(r, "post.vs_fullscreen", "post.fs_tonemap", r->color_format, KLY_BLEND_OPAQUE, false, "tonemap");
    r->fxaa = fullscreen(r, "post.vs_fullscreen", "post.fs_fxaa", r->color_format, KLY_BLEND_OPAQUE, false, "fxaa");
    r->outline = fullscreen(r, "post.vs_fullscreen", "post.fs_outline", r->color_format, KLY_BLEND_ALPHA, false, "outline");
    r->easu = fullscreen(r, "post.vs_fullscreen", "upscale.fs_easu", r->color_format, KLY_BLEND_OPAQUE, false, "easu");
    r->rcas = fullscreen(r, "post.vs_fullscreen", "upscale.fs_rcas", r->color_format, KLY_BLEND_OPAQUE, false, "rcas");
    r->bilinear = fullscreen(r, "post.vs_fullscreen", "upscale.fs_bilinear", r->color_format, KLY_BLEND_OPAQUE, false, "upscale");
    r->temporal = fullscreen(r, "post.vs_fullscreen", "upscale.fs_temporal", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, false, "temporal upscale");
    r->expose = fullscreen(r, "post.vs_fullscreen", "post.fs_expose", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, false, "expose");
    r->shift_hdr = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("shift.vs_fullscreen"), .fs = kly_shader_embedded("shift.fs_composite"),
        .color_count = 1, .color_formats = { RENDER_HDR_FORMAT }, .name = "shift composite (linear)" });
    r->probe_project = kly_rhi_compute_pipeline_create(
        rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("probes.cs_project"), .name = "probe project" });
    r->probe_octa = fullscreen(r, "probes.vs_fullscreen", "probes.fs_octa", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, false, "probe octahedral");
    r->probe_blur = fullscreen(r, "probes.vs_fullscreen", "probes.fs_blur", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, false, "probe blur");
    r->shift_velocity = kly_rhi_graphics_pipeline_create(rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("shift.vs_fullscreen"), .fs = kly_shader_embedded("shift.fs_velocity"),
        .color_count = 1, .color_formats = { RENDER_VELOCITY_FORMAT }, .name = "shift velocity" });
    r->linear = material_sampler(r);
    KlySamplerDesc clamp = { .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP, .address_w = KLY_ADDRESS_CLAMP,
                             .name = "linear clamp" };
    r->linear_clamp = kly_rhi_sampler_create(rhi, &clamp);
    clamp.min_filter = clamp.mag_filter = clamp.mip_filter = KLY_FILTER_NEAREST;
    clamp.name = "point clamp";
    r->point_clamp = kly_rhi_sampler_create(rhi, &clamp);
    bool ok = r->cull.id && r->hiz.id && r->clusters.id && r->shift.id && r->sky.id && r->taa.id && r->bloom_down.id &&
              r->bloom_up.id && r->tonemap.id && r->fxaa.id && r->outline.id && r->linear.id && r->linear_clamp.id && r->point_clamp.id &&
              r->easu.id && r->rcas.id && r->bilinear.id && r->temporal.id && r->cull_compact.id && r->cull_count.id &&
              r->expose.id && r->shift_hdr.id && r->shift_velocity.id && r->probe_project.id && r->probe_octa.id &&
              r->probe_blur.id;
    ok = render_effects_create(r) && ok;
    ok = material_samplers_create(r) && ok;
    /* The common variants up front, so a broken shader fails here. */
    ok = ok && render_mesh_pipeline(r, RP_DEPTH, 0).id && render_mesh_pipeline(r, RP_BASIC, 0).id &&
         render_mesh_pipeline(r, RP_PBR, 0).id;
    if (!ok) {
        kly_log_error("render: renderer pipelines failed");
        kly_renderer_destroy(r);
        return NULL;
    }
    return r;
}

void kly_renderer_destroy(KlyRenderer *r) {
    if (!r) return;
    KlyRhi *rhi = r->rhi;
    kly_vec_foreach(struct PendingParams, p, &r->pending_params) kly_free(p->words);
    kly_vec_free(&r->pending_params);
    if (r->table_staged) {
        kly_vec_free(&r->table_staged->bytes);
        kly_vec_free(&r->table_staged->copies);
        kly_free(r->table_staged);
    }
    kly_vec_free(&r->table_uploads);
    kly_vec_foreach(struct TableStaging, st, &r->table_stagings) kly_rhi_buffer_destroy(rhi, st->buffer);
    kly_vec_free(&r->table_stagings);
    KlyPipeline ps[] = { r->cull, r->hiz, r->clusters, r->shift, r->sky, r->taa, r->bloom_down, r->bloom_up, r->tonemap, r->fxaa,
                         r->outline, r->easu, r->rcas, r->bilinear, r->temporal, r->expose, r->shift_hdr, r->shift_velocity,
                         r->probe_project, r->probe_octa, r->probe_blur };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(ps); i++) kly_rhi_pipeline_destroy(rhi, ps[i]);
    kly_rhi_pipeline_destroy(rhi, r->cull_compact);
    kly_rhi_pipeline_destroy(rhi, r->cull_count);
    render_effects_destroy(r);
    render_celestial_destroy(r);
    render_material_shaders_destroy(r);
    for (uint32_t i = 1; i < KLY_MATERIAL_SAMPLER_COUNT; i++) kly_rhi_sampler_destroy(rhi, r->mat_samplers[i]);
    kly_rhi_buffer_destroy(rhi, r->sampler_table);
    for (uint32_t k = 0; k < RP_COUNT; k++)
        for (uint32_t v = 0; v < PK_COUNT; v++) kly_rhi_pipeline_destroy(rhi, r->mesh[k][v]);
    kly_vec_foreach(RenderShiftShader, s, &r->shift_shaders) {
        kly_rhi_pipeline_destroy(rhi, s->pipeline);
        kly_rhi_pipeline_destroy(rhi, s->hdr);
    }
    kly_vec_free(&r->shift_shaders);
    kly_rhi_sampler_destroy(rhi, r->linear);
    kly_rhi_sampler_destroy(rhi, r->linear_clamp);
    kly_rhi_sampler_destroy(rhi, r->point_clamp);
    if (r->texture_live) kly_log_warn("render: %u textures still referenced at shutdown", r->texture_live);
    render_stream_loader_stop(r); /* queued loads finish first: they read the sources */
    kly_vec_foreach(RenderTexture, t, &r->textures) {
        kly_free(t->load);
        kly_rhi_buffer_destroy(rhi, t->load_buf);
        kly_rhi_buffer_destroy(rhi, t->pending_staging);
        kly_rhi_texture_destroy(rhi, t->tex);
        kly_rhi_texture_destroy(rhi, t->pending);
        if (t->source.release) t->source.release(t->source.user);
        kly_free(t->owned);
    }
    render_stream_destroy(r);
    kly_vec_free(&r->pending_zones);
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) kly_rhi_buffer_destroy(rhi, r->placement_bufs[i]);
    kly_vec_foreach(KlyTexture, t, &r->luts) kly_rhi_texture_destroy(rhi, *t);
    kly_vec_free(&r->luts);
    kly_vec_free(&r->textures);
    kly_vec_free(&r->free_textures);
    kly_map_free(&r->texture_index);
    kly_free(r);
}

KlyRhi *kly_renderer_rhi(const KlyRenderer *r) { return r->rhi; }

/* ---- Settings -------------------------------------------------------------------------- */

void kly_render_settings_default(KlyRenderSettings *s) {
    *s = (KlyRenderSettings){
        .shadow_quality = 3, .shadow_cascades = 3, .shadow_distance = 150.0f, .aa = KLY_AA_TAA,
        .sharpening = 0.3f, .bloom = true, .brightness = 1.0f, .anisotropy = 8, .texture_quality = 2,
        .ambient_occlusion = KLY_AO_GTAO, .volumetric_fog = 2, .depth_of_field = true, .view_distance = 2000.0f,
        .auto_exposure = true, .render_scale = 1.0f, .grading = KLY_GRADING_FULL,
    };
}

static double applied(const KlySettings *s, const char *key, double dflt) {
    double v;
    return kly_setting_applied(s, key, &v) ? v : dflt;
}

void kly_render_settings_from(const KlySettings *s, KlyRenderSettings *o) {
    kly_render_settings_default(o);
    if (!s) return;
    o->shadow_quality = (uint32_t)applied(s, "render.shadows.quality", o->shadow_quality);
    o->shadow_cascades = (uint32_t)KLY_CLAMP(applied(s, "render.shadows.cascades", o->shadow_cascades), 1.0, 4.0);
    o->shadow_distance = (float)applied(s, "render.shadows.distance", o->shadow_distance);
    o->aa = (KlyAaMode)(uint32_t)applied(s, "render.aa.mode", o->aa);
    o->sharpening = (float)applied(s, "render.aa.sharpening", o->sharpening);
    o->bloom = applied(s, "render.post.bloom", o->bloom) != 0;
    o->chromatic_aberration = applied(s, "render.post.chromatic_aberration", 0) != 0;
    o->film_grain = applied(s, "render.post.film_grain", 0) != 0;
    o->brightness = (float)applied(s, "display.brightness", o->brightness);
    o->anisotropy = (uint32_t)KLY_CLAMP(applied(s, "render.anisotropy", o->anisotropy), 1.0, 16.0);
    o->texture_quality = (uint32_t)applied(s, "render.texture.quality", o->texture_quality);
    o->ambient_occlusion = (uint32_t)KLY_CLAMP(applied(s, "render.ao", o->ambient_occlusion), 0.0, 2.0);
    o->volumetric_fog = (uint32_t)KLY_CLAMP(applied(s, "render.volumetric_fog", o->volumetric_fog), 0.0, 2.0);
    o->motion_blur = applied(s, "render.post.motion_blur", o->motion_blur) != 0;
    o->depth_of_field = applied(s, "render.post.depth_of_field", o->depth_of_field) != 0;
    o->view_distance = (float)applied(s, "render.view_distance", o->view_distance);
    o->auto_exposure = applied(s, "render.post.auto_exposure", o->auto_exposure) != 0;
    o->render_scale = (float)KLY_CLAMP(applied(s, "display.render_scale", o->render_scale), 0.25, 2.0);
    o->upscaler = (uint32_t)KLY_CLAMP(applied(s, "render.aa.upscaler", o->upscaler), 0.0, 3.0);
    o->mesh_lod_bias = (float)KLY_CLAMP(applied(s, "render.mesh_lod_bias", o->mesh_lod_bias), -4.0, 4.0);
    o->grading = (uint32_t)KLY_CLAMP(applied(s, "render.post.grading", o->grading), 0.0, 2.0);
}

void kly_render_internal_size(const KlyRenderer *r, uint32_t ow, uint32_t oh, uint32_t *w, uint32_t *h) {
    float sc = r->settings.render_scale > 0 ? KLY_CLAMP(r->settings.render_scale, 0.25f, 2.0f) : 1.0f;
    *w = KLY_MAX((uint32_t)lrintf((float)ow * sc), 1u);
    *h = KLY_MAX((uint32_t)lrintf((float)oh * sc), 1u);
}

uint32_t kly_render_view_flags(const KlyRenderer *r) { return r->settings.auto_exposure ? KLY_VIEW_AUTO_EXPOSURE : 0u; }

bool kly_renderer_set_settings(KlyRenderer *r, const KlyRenderSettings *s) {
    KlyRenderSettings old = r->settings;
    r->settings = *s;
    r->settings.shadow_quality = KLY_MIN(s->shadow_quality, 4u);
    r->settings.shadow_cascades = KLY_CLAMP(s->shadow_cascades, 1u, KLY_RENDER_MAX_CASCADES);
    if (!(r->settings.brightness > 0)) r->settings.brightness = 1.0f;
    bool rebuilt = false;
    if (r->settings.shadow_quality != old.shadow_quality) {
        /* depth bias is pipeline state: shadow variants are rebuilt on use */
        for (uint32_t v = 0; v < PK_COUNT; v++) {
            kly_rhi_pipeline_destroy(r->rhi, r->mesh[RP_SHADOW][v]);
            r->mesh[RP_SHADOW][v] = (KlyPipeline){ 0 };
        }
        render_material_shaders_reset_kind(r, RP_SHADOW);
        rebuilt = true;
    }
    if (r->settings.anisotropy != old.anisotropy) {
        kly_rhi_sampler_destroy(r->rhi, r->linear);
        r->linear = material_sampler(r);
        rebuilt = true;
    }
    return rebuilt;
}

const KlyRenderSettings *kly_renderer_settings(const KlyRenderer *r) { return &r->settings; }

/* ---- Zones ------------------------------------------------------------------------------ */

static KlyBuffer upload(KlyRenderer *r, const void *data, uint64_t size, uint32_t usage, const char *name) {
    /* Empty arrays still get a (16-byte) buffer so every bindless slot is valid. */
    KlyBuffer b = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = size ? size : 16, .usage = usage | KLY_BUFFER_STORAGE, .name = name });
    if (!b.id || !data || !size) return b;
    if (r->collect) { /* async: staged now, copied on the transfer queue at the next frame */
        ZoneStaging *s = r->collect;
        uint64_t at = KLY_ALIGN_UP((uint64_t)s->bytes.len, 16ull);
        kly_vec_resize(&s->bytes, (uint32_t)(at + size));
        memcpy(s->bytes.data + at, data, (size_t)size);
        kly_vec_push(&s->copies, ((ZoneCopy){ b, at, size }));
    } else {
        kly_rhi_upload_buffer_now(r->rhi, b, 0, data, size);
    }
    return b;
}

void kly_renderer_set_async_uploads(KlyRenderer *r, bool on) { r->async_uploads = on; }

void kly_renderer_set_upscaler_plugin(KlyRenderer *r, const KlyUpscalerPlugin *plugin) {
    r->plugin = plugin && plugin->upscale ? *plugin : (KlyUpscalerPlugin){ 0 };
}
bool kly_renderer_has_upscaler_plugin(const KlyRenderer *r) { return r->plugin.upscale != NULL; }

uint32_t render_placement_add(KlyRenderer *r, const KlyViewZone *vz, uint32_t *buffer) {
    *buffer = KLY_BINDLESS_NONE;
    if (!vz->placed && !vz->clip) return KLY_BINDLESS_NONE;
    KlyRhi *rhi = r->rhi;
    uint32_t slot = kly_rhi_frame_slot(rhi);
    uint64_t frame = kly_rhi_frame_index(rhi) + 1;
    if (!r->placement_bufs[slot].id) {
        r->placement_bufs[slot] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = sizeof(RenderGpuPlacement) * RENDER_MAX_PLACEMENTS,
                                                                              .usage = KLY_BUFFER_STORAGE, .memory = KLY_MEMORY_UPLOAD,
                                                                              .name = "zone placements" });
        if (!r->placement_bufs[slot].id) return KLY_BINDLESS_NONE;
    }
    if (r->placement_frame != frame) { /* the slot's previous frame has finished */
        r->placement_frame = frame;
        r->placement_used = 0;
    }
    if (r->placement_used == RENDER_MAX_PLACEMENTS) return KLY_BINDLESS_NONE;
    RenderGpuPlacement gp;
    memset(&gp, 0, sizeof gp);
    const KlyMat4 m = vz->placed ? vz->placement : kly_mat4_identity();
    for (int row = 0; row < 3; row++)
        for (int c = 0; c < 4; c++) gp.rows[row][c] = m.m[c * 4 + row];
    float nm[3][3];
    render_normal_matrix(m, nm);
    for (int row = 0; row < 3; row++)
        for (int c = 0; c < 3; c++) gp.normal[row][c] = nm[row][c];
    KlyVec4 pl = vz->clip ? vz->clip_plane : kly_v4(0, 0, 0, 1);
    memcpy(gp.plane, &pl, sizeof gp.plane);
    /* last frame's placement: where the velocity pass puts the previous position */
    const KlyMat4 pm = vz->placed && vz->has_prev_placement ? vz->prev_placement : m;
    for (int row = 0; row < 3; row++)
        for (int c = 0; c < 4; c++) gp.prev_rows[row][c] = pm.m[c * 4 + row];
    RenderGpuPlacement *dst = kly_rhi_buffer_map(rhi, r->placement_bufs[slot]);
    dst[r->placement_used] = gp;
    *buffer = kly_rhi_buffer_bindless(rhi, r->placement_bufs[slot]);
    return r->placement_used++;
}

bool kly_render_temporal_upscaling(const KlyRenderer *r) {
    uint32_t u = r->settings.upscaler;
    return (u == KLY_UPSCALER_TEMPORAL || u == KLY_UPSCALER_PLUGIN) && r->settings.render_scale < 0.999f;
}
bool kly_renderer_async_uploads(const KlyRenderer *r) { return r->async_uploads; }

bool kly_renderer_zone_resident(const KlyRenderZone *z) {
    if (!z) return false;
    if (z->staged) return false;
    return !z->upload_sync.value || kly_rhi_sync_done(z->r->rhi, z->upload_sync);
}

static void zone_uploads_submit(KlyRenderer *r);

void render_zone_uploads_flush(KlyRenderer *r, KlyRenderGraph *g) {
    uint64_t frame = kly_rhi_frame_index(r->rhi) + 1;
    if (r->upload_frame != frame) {
        r->upload_frame = frame;
        table_uploads_update(r, frame, false); /* copies finished by now draw this frame */
        /* blocks no zone took: staged with this submission (no CPU wait),
         * which the frame's graphs wait for on the GPU */
        r->params_sync = (KlySyncPoint){ 0 };
        bool blocks = r->pending_params.len != 0;
        if (blocks) {
            if (!r->table_staged) r->table_staged = KLY_NEW(ZoneStaging);
            for (uint32_t i = 0; i < r->pending_params.len; i++) {
                struct PendingParams *p = &r->pending_params.data[i];
                stage_copy(r->table_staged, p->buffer, p->words, (uint64_t)p->count * 4);
                kly_free(p->words);
            }
            kly_vec_clear(&r->pending_params);
        }
        zone_uploads_submit(r);
        if (blocks) r->params_sync = r->upload_last;
    }
    if (g && r->params_sync.value) kly_rg_wait(g, r->params_sync);
}

void kly_renderer_submit_uploads(KlyRenderer *r) {
    if (!r) return;
    render_params_flush(r);
    zone_uploads_submit(r);
}

void kly_renderer_wait_resident(KlyRenderer *r) {
    if (!r) return;
    render_params_flush(r);
    zone_uploads_submit(r);
    if (r->upload_last.value) kly_rhi_sync_wait(r->rhi, r->upload_last); /* one queue: covers the earlier ones */
    table_uploads_update(r, kly_rhi_frame_index(r->rhi) + 1, true); /* every table submitted is drawable now */
}

static void zone_uploads_submit(KlyRenderer *r) {
    if (!r->pending_zones.len && !r->table_staged) return;
    /* graphics queue: the barrier below covers every stage that reads zone
     * buffers (a queue of its own would still need it when it shares the
     * hardware queue: same-queue submissions are ordered, not synchronised) */
    KlyCmd *cmd = kly_rhi_cmd_begin(r->rhi, KLY_QUEUE_GRAPHICS);
    for (uint32_t i = 0; i < r->pending_zones.len; i++) {
        KlyRenderZone *z = r->pending_zones.data[i];
        ZoneStaging *s = z->staged;
        z->staging = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = KLY_MAX((uint64_t)s->bytes.len, 16ull),
                                                                     .memory = KLY_MEMORY_UPLOAD, .name = "zone staging" });
        memcpy(kly_rhi_buffer_map(r->rhi, z->staging), s->bytes.data, s->bytes.len);
        kly_vec_foreach(ZoneCopy, c, &s->copies) kly_cmd_copy_buffer(cmd, z->staging, c->src_offset, c->dst, 0, c->size);
    }
    /* standalone material tables (and their parameter blocks) */
    KlyBuffer table_staging = { 0 };
    if (r->table_staged) {
        ZoneStaging *s = r->table_staged;
        table_staging = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = KLY_MAX((uint64_t)s->bytes.len, 16ull),
                                                                        .memory = KLY_MEMORY_UPLOAD, .name = "table staging" });
        memcpy(kly_rhi_buffer_map(r->rhi, table_staging), s->bytes.data, s->bytes.len);
        kly_vec_foreach(ZoneCopy, c, &s->copies) kly_cmd_copy_buffer(cmd, table_staging, c->src_offset, c->dst, 0, c->size);
        kly_vec_free(&s->bytes);
        kly_vec_free(&s->copies);
        kly_free(s);
        r->table_staged = NULL;
    }
    KlyBarrier b = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE,
                     .after = KLY_RHI_ACCESS_INDEX | KLY_RHI_ACCESS_INDIRECT | KLY_RHI_ACCESS_VERTEX | KLY_RHI_ACCESS_SHADER_READ |
                              KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_TRANSFER_READ };
    kly_cmd_barriers(cmd, &b, 1);
    KlySyncPoint sp = kly_rhi_submit(r->rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    r->upload_last = sp;
    kly_vec_foreach(struct TableUpload, t, &r->table_uploads) if (!t->sync.value) t->sync = sp;
    if (table_staging.id) kly_vec_push(&r->table_stagings, ((struct TableStaging){ table_staging, sp }));
    kly_vec_foreach(KlyRenderZone *, zp, &r->pending_zones) {
        KlyRenderZone *z = *zp;
        z->upload_sync = sp;
        kly_vec_free(&z->staged->bytes);
        kly_vec_free(&z->staged->copies);
        kly_free(z->staged);
        z->staged = NULL;
    }
    kly_vec_clear(&r->pending_zones);
}

void kly_renderer_zone_set_hidden(KlyRenderZone *z, bool hidden) {
    if (z) z->hidden = hidden;
}

void kly_renderer_zone_set_materials_hidden(KlyRenderZone *z, uint64_t mask) {
    if (z) z->hidden_materials = mask;
}

void kly_renderer_zone_set_materials_fade(KlyRenderZone *z, uint64_t fade_out, uint64_t fade_in, float t) {
    if (!z) return;
    z->fade_out_materials = fade_out, z->fade_in_materials = fade_in;
    z->materials_fade = t > 0 && t < 1 ? t : 0;
}

bool render_zone_ready(KlyRenderer *r, KlyRenderZone *z, KlyRenderGraph *g) {
    if (z->staged || z->hidden) return false;
    if (z->patch_sync.value) kly_rg_wait(g, z->patch_sync); /* merged entities hidden or shown */
    if (!z->upload_sync.value) return true;
    if (!kly_rhi_sync_done(r->rhi, z->upload_sync)) return false;
    /* done: the graph waits for it (a no-op wait, but it orders the copies
     * before every queue's reads) and the staging buffer can go */
    kly_rg_wait(g, z->upload_sync);
    if (z->staging.id) {
        kly_rhi_buffer_destroy(r->rhi, z->staging);
        z->staging = (KlyBuffer){ 0 };
    }
    return true;
}

static uint32_t unorm8(float v) { return (uint32_t)(fminf(fmaxf(v, 0.0f), 1.0f) * 255.0f + 0.5f); }

static float linear_to_srgb(float v) {
    v = fminf(fmaxf(v, 0.0f), 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

static RenderGpuMaterial gpu_material(const KlyRenderer *r, const KlyMaterialDesc *d) {
    uint32_t mask = d->texture_mask;
    float cw = d->contour_width > 0 && isfinite(d->contour_width) ? fminf(d->contour_width, 16.0f) : 0.0f;
    uint32_t ct = unorm8(linear_to_srgb(d->contour_color.x)) | unorm8(linear_to_srgb(d->contour_color.y)) << 8 |
                  unorm8(linear_to_srgb(d->contour_color.z)) << 16 | unorm8(isfinite(d->tempera) ? d->tempera : 0.0f) << 24;
    return (RenderGpuMaterial){
        .contour_tempera = ct,
        .contour_width = cw,
        .params = d->shader ? d->params : KLY_BINDLESS_NONE,
        .samplers = kly_rhi_buffer_bindless(r->rhi, r->sampler_table),
        .base_color = { d->base_color.x, d->base_color.y, d->base_color.z, d->base_color.w },
        .roughness = d->roughness,
        .metallic = d->metallic,
        .normal_scale = d->normal_scale != 0 ? d->normal_scale : 1.0f,
        .alpha_cutoff = d->alpha_cutoff > 0 ? d->alpha_cutoff : 0.5f,
        .emissive = { d->emissive.x, d->emissive.y, d->emissive.z },
        .flags = d->flags,
        .base_tex = d->base_color_texture,
        .normal_tex = (mask & KLY_MATERIAL_TEX_NORMAL) ? d->normal_texture : KLY_BINDLESS_NONE,
        .mr_tex = (mask & KLY_MATERIAL_TEX_METAL_ROUGH) ? d->metal_rough_texture : KLY_BINDLESS_NONE,
        .emissive_tex = (mask & KLY_MATERIAL_TEX_EMISSIVE) ? d->emissive_texture : KLY_BINDLESS_NONE,
        .occlusion_tex = (mask & KLY_MATERIAL_TEX_OCCLUSION) ? d->occlusion_texture : KLY_BINDLESS_NONE,
        .occlusion_strength = d->occlusion_strength > 0 ? d->occlusion_strength : 1.0f,
        .wrap = d->wrap > 0 ? (d->wrap < 1 ? d->wrap : 1.0f) : 0.0f,
        .toon = d->toon >= 2 ? d->toon : 0.0f,
    };
}

static KlyMat4 instance_matrix(const KlyGpuInstance *in) {
    KlyMat4 m = kly_mat4_identity();
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++) m.m[c * 4 + r] = in->model[r][c];
    return m;
}

KlyRenderZone *kly_renderer_zone_create(KlyRenderer *r, const KlyZoneBatch *b, const KlyMaterialDesc *materials,
                                        uint32_t material_count) {
    KlyRenderZone *z = KLY_NEW(KlyRenderZone);
    z->r = r;
    if (r->async_uploads) {
        z->staged = KLY_NEW(ZoneStaging);
        r->collect = z->staged;
        /* parameter blocks made for it (or before it): copied with it */
        for (uint32_t i = 0; i < r->pending_params.len; i++) {
            struct PendingParams *p = &r->pending_params.data[i];
            uint64_t at = KLY_ALIGN_UP((uint64_t)z->staged->bytes.len, 16ull);
            kly_vec_resize(&z->staged->bytes, (uint32_t)(at + (uint64_t)p->count * 4));
            memcpy(z->staged->bytes.data + at, p->words, (size_t)p->count * 4);
            kly_vec_push(&z->staged->copies, ((ZoneCopy){ p->buffer, at, (uint64_t)p->count * 4 }));
            kly_free(p->words);
        }
        kly_vec_clear(&r->pending_params);
    } else {
        render_params_flush(r); /* drawn as soon as it exists */
    }
    z->item_count = b->item_count;
    z->group_count = b->group_count;
    z->vertex_count = b->vertex_count;
    z->cluster_count = b->cluster_count;
    z->bounds = b->bounds;
    z->vertices = upload(r, b->vertices, (uint64_t)b->vertex_count * sizeof(KlyGpuVertex), 0, "zone vertices");
    z->indices = upload(r, b->indices, (uint64_t)b->index_count * 4, KLY_BUFFER_INDEX, "zone indices");
    z->clusters = upload(r, b->clusters, (uint64_t)b->cluster_count * sizeof(KlyGpuCluster), 0, "zone clusters");
    z->instances = upload(r, b->instances, (uint64_t)b->instance_count * sizeof(KlyGpuInstance), 0, "zone instances");
    z->items = upload(r, b->items, (uint64_t)b->item_count * sizeof(KlyDrawItem), 0, "zone items");
    z->groups = upload(r, b->groups, (uint64_t)b->group_count * sizeof(KlyDrawGroup), 0, "zone groups");
    z->draws = upload(r, b->draws, (uint64_t)b->draw_count * sizeof(KlyDrawIndexedIndirect), KLY_BUFFER_INDIRECT, "zone draws");
    if (b->morph) z->morph = upload(r, b->morph, (uint64_t)b->vertex_count * sizeof(KlyGpuMorph), 0, "zone morph targets");
    if (b->attrs) z->attrs = upload(r, b->attrs, (uint64_t)b->vertex_count * sizeof(KlyGpuVertexAttr), 0, "zone vertex attributes");
    if (b->item_lods) {
        z->item_lods = upload(r, b->item_lods, (uint64_t)b->item_count * 4, 0, "zone item lods");
        z->lod_groups = upload(r, b->lod_groups, (uint64_t)b->lod_group_count * sizeof(KlyGpuLodGroup), 0, "zone lod groups");
    }
    uint32_t *ig = KLY_NEW_ARRAY(uint32_t, KLY_MAX(KLY_MAX(b->item_count, b->group_count), 1u));
    z->group_bounds = KLY_NEW_ARRAY(KlyAabb, b->group_count ? b->group_count : 1);
    for (uint32_t gi = 0; gi < b->group_count; gi++) {
        KlyAabb gb = kly_aabb_empty();
        for (uint32_t i = 0; i < b->groups[gi].item_count; i++) {
            uint32_t it = b->groups[gi].first_item + i;
            ig[it] = gi;
            const KlyGpuCluster *cl = &b->clusters[b->items[it].cluster];
            KlyAabb cb = { kly_v3(cl->aabb_min[0], cl->aabb_min[1], cl->aabb_min[2]),
                           kly_v3(cl->aabb_max[0], cl->aabb_max[1], cl->aabb_max[2]) };
            KlyAabb wb = kly_aabb_transform(cb, instance_matrix(&b->instances[b->items[it].instance]));
            kly_aabb_expand(&gb, wb.min);
            kly_aabb_expand(&gb, wb.max);
        }
        z->group_bounds[gi] = gb;
    }
    z->instance_count = b->instance_count;
    z->entity_range_count = b->entity_range_count;
    z->entity_ranges = KLY_NEW_ARRAY(KlyEntityRange, b->entity_range_count ? b->entity_range_count : 1);
    if (b->entity_range_count) memcpy(z->entity_ranges, b->entity_ranges, sizeof(KlyEntityRange) * b->entity_range_count);
    z->instance_guids = KLY_NEW_ARRAY(uint64_t, b->instance_count ? b->instance_count : 1);
    if (b->instance_guids && b->instance_count)
        memcpy(z->instance_guids, b->instance_guids, sizeof(uint64_t) * b->instance_count);
    z->instance_bounds = KLY_NEW_ARRAY(KlyAabb, b->instance_count ? b->instance_count : 1);
    for (uint32_t i = 0; i < b->instance_count; i++) z->instance_bounds[i] = kly_aabb_empty();
    for (uint32_t it = 0; it < b->item_count; it++) {
        const KlyGpuCluster *cl = &b->clusters[b->items[it].cluster];
        KlyAabb *ib = &z->instance_bounds[b->items[it].instance];
        kly_aabb_expand(ib, kly_v3(cl->aabb_min[0], cl->aabb_min[1], cl->aabb_min[2]));
        kly_aabb_expand(ib, kly_v3(cl->aabb_max[0], cl->aabb_max[1], cl->aabb_max[2]));
    }
    z->item_groups = upload(r, ig, (uint64_t)b->item_count * 4, 0, "zone item groups");
    for (uint32_t gi = 0; gi < b->group_count; gi++) ig[gi] = b->groups[gi].draw_count;
    z->draw_counts = upload(r, ig, (uint64_t)b->group_count * 4, KLY_BUFFER_INDIRECT, "zone draw counts");
    kly_free(ig);
    /* Materials referenced by groups but missing from the table draw magenta. */
    uint32_t needed = material_count;
    for (uint32_t gi = 0; gi < b->group_count; gi++) needed = KLY_MAX(needed, b->groups[gi].material + 1);
    RenderGpuMaterial *mats = KLY_NEW_ARRAY(RenderGpuMaterial, needed ? needed : 1);
    z->material_shaders = KLY_NEW_ARRAY(uint32_t, needed ? needed : 1);
    z->material_pipeline = KLY_NEW_ARRAY(uint32_t, needed ? needed : 1);
    z->material_params = KLY_NEW_ARRAY(KlyBuffer, needed ? needed : 1);
    z->material_textures = KLY_NEW_ARRAY(RenderU64Vec, needed ? needed : 1);
    z->material_descs = KLY_NEW_ARRAY(KlyMaterialDesc, needed ? needed : 1);
    for (uint32_t m = 0; m < needed; m++) {
        if (m < material_count) z->material_descs[m] = materials[m];
        if (m < material_count) {
            mats[m] = gpu_material(r, &materials[m]);
            z->material_shaders[m] = materials[m].shader;
            z->material_pipeline[m] = materials[m].flags & KLY_RENDER_MATERIAL_PIPELINE_MASK;
        } else {
            KlyMaterialDesc magenta = { .base_color = { 1, 0, 1, 1 }, .roughness = 1, .base_color_texture = KLY_BINDLESS_NONE };
            mats[m] = gpu_material(r, &magenta);
        }
    }
    z->material_count = needed;
    z->materials = upload(r, mats, sizeof(RenderGpuMaterial) * (needed ? needed : 1), 0, "zone materials");
    kly_free(mats);
    z->cpu_groups = KLY_NEW_ARRAY(KlyDrawGroup, b->group_count ? b->group_count : 1);
    memcpy(z->cpu_groups, b->groups, sizeof(KlyDrawGroup) * b->group_count);
    for (uint32_t gi = 0; gi < b->group_count; gi++)
        z->cull_chunks = KLY_MAX(z->cull_chunks, (b->groups[gi].item_count + RENDER_CULL_CHUNK - 1) / RENDER_CULL_CHUNK);
    if (z->staged) {
        r->collect = NULL;
        kly_vec_push(&r->pending_zones, z);
    }
    return z;
}

void kly_renderer_zone_adopt_textures(KlyRenderZone *z, const uint64_t *guids, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) kly_vec_push(&z->textures, guids[i]);
}

void kly_renderer_zone_adopt_buffer(KlyRenderZone *z, KlyBuffer buffer) {
    if (z && buffer.id) kly_vec_push(&z->owned_buffers, buffer);
}

uint32_t kly_renderer_zone_material_count(const KlyRenderZone *z) { return z ? z->material_count : 0; }

void kly_renderer_zone_set_material_keys(KlyRenderZone *z, const uint64_t *keys, uint32_t count) {
    if (!z) return;
    if (!z->material_keys) z->material_keys = KLY_NEW_ARRAY(uint64_t, z->material_count ? z->material_count : 1);
    for (uint32_t i = 0; i < z->material_count; i++) z->material_keys[i] = i < count && keys ? keys[i] : 0;
}

bool kly_renderer_zone_material(const KlyRenderZone *z, uint32_t index, KlyMaterialDesc *out) {
    if (!z || index >= z->material_count) return false;
    *out = z->material_descs[index];
    return true;
}

uint64_t kly_renderer_zone_material_key(const KlyRenderZone *z, uint32_t index) {
    return z && z->material_keys && index < z->material_count ? z->material_keys[index] : 0;
}

void kly_renderer_zone_adopt_material_params(KlyRenderZone *z, uint32_t index, KlyBuffer buffer) {
    if (!z || index >= z->material_count) {
        if (z && buffer.id) kly_rhi_buffer_destroy(z->r->rhi, buffer);
        return;
    }
    if (z->material_params[index].id) kly_rhi_buffer_destroy(z->r->rhi, z->material_params[index]); /* deferred past in-flight frames */
    z->material_params[index] = buffer;
}

void kly_renderer_zone_adopt_material_textures(KlyRenderZone *z, uint32_t index, const uint64_t *guids, uint32_t count) {
    if (!z || index >= z->material_count) {
        for (uint32_t i = 0; z && i < count; i++) kly_renderer_texture_release(z->r, guids[i]);
        return;
    }
    /* the new block's references are taken before the old ones go, so a
     * texture both use stays resident */
    RenderU64Vec old = z->material_textures[index];
    z->material_textures[index] = (RenderU64Vec){ 0 };
    for (uint32_t i = 0; i < count; i++) kly_vec_push(&z->material_textures[index], guids[i]);
    kly_vec_foreach(uint64_t, g, &old) kly_renderer_texture_release(z->r, *g);
    kly_vec_free(&old);
}

bool kly_renderer_zone_update_materials(KlyRenderZone *z, const KlyMaterialDesc *materials, uint32_t count) {
    if (!z || !materials || count != z->material_count) return false;
    KlyRenderer *r = z->r;
    RenderGpuMaterial *mats = KLY_NEW_ARRAY(RenderGpuMaterial, count ? count : 1);
    bool rekey = false;
    for (uint32_t m = 0; m < count; m++) {
        const KlyMaterialDesc d = materials[m];
        uint32_t pipe = d.flags & KLY_RENDER_MATERIAL_PIPELINE_MASK;
        rekey |= pipe != z->material_pipeline[m];
        z->material_pipeline[m] = pipe;
        mats[m] = gpu_material(r, &d);
        z->material_shaders[m] = d.shader;
        z->material_descs[m] = d;
    }
    /* Blend mode or double-sidedness changed: draw groups are keyed by
     * (pipeline flags, material) and hold one material each, so they are
     * re-keyed in place (recording reads the CPU copy; culling reads the
     * double-sided bit from a new GPU copy, in-flight frames keep theirs). */
    if (rekey) {
        for (uint32_t gi = 0; gi < z->group_count; gi++) {
            KlyDrawGroup *g = &z->cpu_groups[gi];
            if (g->material >= count) continue;
            g->pipeline_key = (g->pipeline_key & ~(uint32_t)KLY_RENDER_MATERIAL_PIPELINE_MASK) | z->material_pipeline[g->material];
        }
        KlyBuffer ng = upload(r, z->cpu_groups, (uint64_t)z->group_count * sizeof(KlyDrawGroup), 0, "zone groups");
        if (ng.id) {
            kly_rhi_buffer_destroy(r->rhi, z->groups);
            z->groups = ng;
        }
    }
    /* a new table: frames in flight keep reading the old one, destroyed after them */
    KlyBuffer nb = upload(r, mats, sizeof(RenderGpuMaterial) * (count ? count : 1), 0, "zone materials");
    kly_free(mats);
    if (!nb.id) return false;
    kly_rhi_buffer_destroy(r->rhi, z->materials);
    z->materials = nb;
    return true;
}

void kly_renderer_zone_destroy(KlyRenderer *r, KlyRenderZone *z) {
    if (!z) return;
    if (z->staged) {
        for (uint32_t i = 0; i < r->pending_zones.len; i++)
            if (r->pending_zones.data[i] == z) {
                kly_vec_remove_at(&r->pending_zones, i);
                break;
            }
        kly_vec_free(&z->staged->bytes);
        kly_vec_free(&z->staged->copies);
        kly_free(z->staged);
    }
    kly_rhi_buffer_destroy(r->rhi, z->staging); /* deferred past the frames (and copies) using it */
    KlyBuffer bufs[] = { z->vertices, z->indices, z->clusters, z->instances, z->items, z->item_groups, z->groups, z->draws, z->materials,
                         z->draw_counts, z->item_lods, z->lod_groups, z->morph, z->attrs };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); i++) kly_rhi_buffer_destroy(r->rhi, bufs[i]);
    kly_vec_foreach(uint64_t, g, &z->textures) kly_renderer_texture_release(r, *g);
    kly_vec_free(&z->textures);
    kly_vec_foreach(KlyBuffer, b, &z->owned_buffers) kly_rhi_buffer_destroy(r->rhi, *b);
    kly_vec_free(&z->owned_buffers);
    kly_free(z->material_shaders);
    for (uint32_t m = 0; m < z->material_count; m++) {
        kly_rhi_buffer_destroy(r->rhi, z->material_params[m]);
        kly_vec_foreach(uint64_t, g, &z->material_textures[m]) kly_renderer_texture_release(r, *g);
        kly_vec_free(&z->material_textures[m]);
    }
    kly_free(z->material_params);
    kly_free(z->material_textures);
    kly_free(z->material_pipeline);
    kly_free(z->material_keys);
    kly_free(z->material_descs);
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
        kly_rhi_buffer_destroy(r->rhi, z->dyn_instances[i]);
        kly_rhi_buffer_destroy(r->rhi, z->dyn_prev[i]);
    }
    kly_rhi_buffer_destroy(r->rhi, z->prev_positions);
    kly_free(z->cur);
    kly_free(z->prev);
    kly_free(z->instance_bounds);
    kly_free(z->instance_guids);
    kly_free(z->entity_ranges);
    kly_vec_foreach(struct HiddenEntity, h, &z->hidden_entities) kly_rhi_buffer_destroy(r->rhi, h->stash);
    kly_vec_free(&z->hidden_entities);
    kly_free(z->cpu_groups);
    kly_free(z->group_bounds);
    kly_free(z);
}

/* ---- Motion ------------------------------------------------------------------------------ */

static KlyMat4 gpu_matrix(const KlyGpuInstance *in) {
    KlyMat4 m = kly_mat4_identity();
    for (int row = 0; row < 3; row++)
        for (int c = 0; c < 4; c++) m.m[c * 4 + row] = in->model[row][c];
    return m;
}

static bool zone_make_dynamic(KlyRenderZone *z) {
    if (z->dynamic) return true;
    KlyRhi *rhi = z->r->rhi;
    uint32_t n = KLY_MAX(z->instance_count, 1u);
    z->cur = KLY_NEW_ARRAY(KlyGpuInstance, n);
    z->prev = KLY_NEW_ARRAY(KlyGpuInstance, n);
    /* this frame's instances: still in the staging bytes of an async
     * upload not submitted yet, else on the GPU once its copy finished */
    bool staged = false;
    if (z->staged && z->instance_count) {
        kly_vec_foreach(ZoneCopy, c, &z->staged->copies) {
            if (c->dst.id != z->instances.id) continue;
            memcpy(z->cur, z->staged->bytes.data + c->src_offset, KLY_MIN((size_t)c->size, sizeof(KlyGpuInstance) * z->instance_count));
            staged = true;
        }
    }
    if (!staged && z->upload_sync.value) kly_rhi_sync_wait(rhi, z->upload_sync);
    if (!staged && z->instance_count &&
        !kly_rhi_readback_buffer_now(rhi, z->instances, 0, z->cur, sizeof(KlyGpuInstance) * z->instance_count))
        return false;
    memcpy(z->prev, z->cur, sizeof(KlyGpuInstance) * n);
    for (uint32_t i = 0; i < kly_rhi_info(rhi)->frames_in_flight; i++) {
        KlyBufferDesc d = { .size = sizeof(KlyGpuInstance) * n, .usage = KLY_BUFFER_STORAGE, .memory = KLY_MEMORY_UPLOAD,
                            .name = "zone instances (dynamic)" };
        z->dyn_instances[i] = kly_rhi_buffer_create(rhi, &d);
        d.name = "zone instances (previous)";
        z->dyn_prev[i] = kly_rhi_buffer_create(rhi, &d);
        if (!z->dyn_instances[i].id || !z->dyn_prev[i].id) return false;
    }
    z->dynamic = true;
    return true;
}

/* Zone bounds follow the drawn instances (culling distance, light masks):
 * hidden ones (pooled slots, hidden meshes) are left out. */
static void zone_bounds_update(KlyRenderZone *z) {
    if (!z->cur) return;
    KlyAabb b = kly_aabb_empty();
    for (uint32_t i = 0; i < z->instance_count; i++) {
        if (z->instance_bounds[i].min.x > z->instance_bounds[i].max.x || (z->cur[i].flags & KLY_GPU_INSTANCE_HIDDEN)) continue;
        KlyAabb wb = kly_aabb_transform(z->instance_bounds[i], gpu_matrix(&z->cur[i]));
        kly_aabb_expand(&b, wb.min);
        kly_aabb_expand(&b, wb.max);
    }
    if (b.min.x <= b.max.x) z->bounds = b;
}

/* A new frame: last frame's transforms become the previous ones. */
static void zone_advance(KlyRenderZone *z, uint64_t frame) {
    if (z->cur_frame == frame) return;
    /* prev equals cur unless they moved (hides and motion cuts change both) */
    if (z->moved) {
        memcpy(z->prev, z->cur, sizeof(KlyGpuInstance) * KLY_MAX(z->instance_count, 1u));
        z->dyn_rev++;
    }
    z->moved = false;
    z->cur_frame = frame;
}

bool kly_renderer_zone_set_transforms(KlyRenderZone *z, uint32_t first, uint32_t count, const KlyMat4 *transforms) {
    if (!z || (uint64_t)first + count > z->instance_count || !zone_make_dynamic(z)) return false;
    uint64_t frame = kly_rhi_frame_index(z->r->rhi);
    zone_advance(z, frame);
    for (uint32_t i = 0; i < count; i++) {
        KlyGpuInstance *in = &z->cur[first + i];
        uint32_t entity = in->entity, flags = in->flags;
        KlyMat4 m = transforms[i];
        memset(in, 0, sizeof *in);
        in->flags = flags;
        for (int row = 0; row < 3; row++)
            for (int c = 0; c < 4; c++) in->model[row][c] = m.m[c * 4 + row];
        render_normal_matrix(m, in->normal);
        in->entity = entity;
        in->max_scale = render_max_scale(m);
    }
    z->moved = true;
    z->dyn_rev++;
    zone_bounds_update(z);
    return true;
}

void kly_renderer_zone_cut_motion(KlyRenderZone *z, uint32_t instance) {
    if (!z || !z->cur || instance >= z->instance_count) return;
    zone_advance(z, kly_rhi_frame_index(z->r->rhi));
    z->prev[instance] = z->cur[instance];
    z->dyn_rev++;
}

uint32_t kly_renderer_zone_instances_of(const KlyRenderZone *z, uint64_t guid, uint32_t *out, uint32_t cap) {
    uint32_t n = 0;
    for (uint32_t i = 0; z && guid && i < z->instance_count; i++) {
        if (z->instance_guids[i] != guid) continue;
        if (n < cap) out[n] = i;
        n++;
    }
    return n;
}

bool kly_renderer_zone_instance_hidden(const KlyRenderZone *z, uint32_t instance) {
    return z && z->cur && instance < z->instance_count && (z->cur[instance].flags & KLY_GPU_INSTANCE_HIDDEN);
}

/* ---- merged entities hidden in place ---- */

static struct HiddenEntity *hidden_entity(const KlyRenderZone *z, uint64_t guid) {
    kly_vec_foreach(struct HiddenEntity, h, &z->hidden_entities) if (h->guid == guid) return h;
    return NULL;
}

bool kly_renderer_zone_entity_hidden(const KlyRenderZone *z, uint64_t guid) { return z && hidden_entity(z, guid) != NULL; }

uint32_t kly_renderer_zone_set_entity_hidden(KlyRenderZone *z, uint64_t guid, bool hidden) {
    if (!z || !guid) return 0;
    uint32_t nr = 0, nv = 0;
    for (uint32_t i = 0; i < z->entity_range_count; i++)
        if (z->entity_ranges[i].guid == guid) nr++, nv += z->entity_ranges[i].vertex_count;
    if (!nr || !nv) return nr;
    struct HiddenEntity *h = hidden_entity(z, guid);
    if ((h != NULL) == hidden) return nr; /* already so */
    KlyRenderer *r = z->r;
    KlyRhi *rhi = r->rhi;
    /* the zone's own copies first, when they still wait (they would land on top) */
    if (z->staged) zone_uploads_submit(r);
    /* per vertex: the vertex, then its morph and attribute records (when the zone has them) */
    uint64_t per = sizeof(KlyGpuVertex) + (z->morph.id ? sizeof(KlyGpuMorph) : 0) + (z->attrs.id ? sizeof(KlyGpuVertexAttr) : 0);
    KlyBuffer stash = h ? h->stash : (KlyBuffer){ 0 };
    if (!h) {
        stash = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = per * nv, .usage = KLY_BUFFER_STORAGE,
                                                             .name = "hidden entity vertices" });
        if (!stash.id) return 0;
    }
    KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
    /* after every earlier read of the zone's vertex data (earlier frames, same queue) */
    KlyBarrier before = { .before = KLY_RHI_ACCESS_VERTEX | KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ |
                                    KLY_RHI_ACCESS_TRANSFER_READ | KLY_RHI_ACCESS_TRANSFER_WRITE,
                          .after = KLY_RHI_ACCESS_TRANSFER_READ | KLY_RHI_ACCESS_TRANSFER_WRITE };
    kly_cmd_barriers(cmd, &before, 1);
    struct { KlyBuffer buf; uint64_t size; } streams[3] = { { z->vertices, sizeof(KlyGpuVertex) },
                                                            { z->morph, sizeof(KlyGpuMorph) },
                                                            { z->attrs, sizeof(KlyGpuVertexAttr) } };
    uint64_t at = 0;
    for (int s = 0; s < 3; s++) {
        if (!streams[s].buf.id) continue;
        for (uint32_t i = 0; i < z->entity_range_count; i++) {
            const KlyEntityRange *er = &z->entity_ranges[i];
            if (er->guid != guid || !er->vertex_count) continue;
            uint64_t off = (uint64_t)er->first_vertex * streams[s].size, size = (uint64_t)er->vertex_count * streams[s].size;
            if (hidden) kly_cmd_copy_buffer(cmd, streams[s].buf, off, stash, at, size);
            else kly_cmd_copy_buffer(cmd, stash, at, streams[s].buf, off, size);
            at += size;
        }
    }
    if (hidden) { /* then zeroed: every vertex the same, every triangle a point */
        KlyBarrier mid = { .before = KLY_RHI_ACCESS_TRANSFER_READ, .after = KLY_RHI_ACCESS_TRANSFER_WRITE };
        kly_cmd_barriers(cmd, &mid, 1);
        for (int s = 0; s < 3; s++) {
            if (!streams[s].buf.id) continue;
            for (uint32_t i = 0; i < z->entity_range_count; i++) {
                const KlyEntityRange *er = &z->entity_ranges[i];
                if (er->guid != guid || !er->vertex_count) continue;
                kly_cmd_fill_buffer(cmd, streams[s].buf, (uint64_t)er->first_vertex * streams[s].size,
                                    (uint64_t)er->vertex_count * streams[s].size, 0);
            }
        }
    }
    KlyBarrier after = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_TRANSFER_READ,
                         .after = KLY_RHI_ACCESS_VERTEX | KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ |
                                  KLY_RHI_ACCESS_TRANSFER_READ | KLY_RHI_ACCESS_TRANSFER_WRITE };
    kly_cmd_barriers(cmd, &after, 1);
    z->patch_sync = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
    r->upload_last = z->patch_sync;
    if (hidden) {
        kly_vec_push(&z->hidden_entities, ((struct HiddenEntity){ guid, stash }));
    } else {
        kly_rhi_buffer_destroy(rhi, stash); /* deferred past the copy back */
        kly_vec_remove_at(&z->hidden_entities, (uint32_t)(h - z->hidden_entities.data));
    }
    return nr;
}

bool kly_renderer_zone_set_instance_hidden(KlyRenderZone *z, uint32_t instance, bool hidden) {
    if (!z || instance >= z->instance_count) return false;
    if (kly_renderer_zone_instance_hidden(z, instance) == hidden) return true;
    if (!hidden && !z->dynamic) return true; /* static zones draw everything */
    /* the dynamic path's per-frame host copies carry the flag; this
     * frame's and last frame's instances both change, so the velocity pass
     * sees no motion */
    if (!zone_make_dynamic(z)) return false;
    zone_advance(z, kly_rhi_frame_index(z->r->rhi));
    if (hidden) {
        z->cur[instance].flags |= KLY_GPU_INSTANCE_HIDDEN;
        z->prev[instance].flags |= KLY_GPU_INSTANCE_HIDDEN;
    } else {
        z->cur[instance].flags &= ~KLY_GPU_INSTANCE_HIDDEN;
        z->prev[instance].flags &= ~KLY_GPU_INSTANCE_HIDDEN;
    }
    z->dyn_rev++;
    if (z->moved) zone_bounds_update(z); /* zones whose instances move: bounds from the drawn ones */
    return true;
}

KlyBuffer kly_renderer_zone_prev_positions(KlyRenderZone *z) {
    if (!z) return (KlyBuffer){ 0 };
    if (!z->prev_positions.id) {
        uint64_t n = KLY_MAX(kly_rhi_buffer_size(z->r->rhi, z->vertices) / sizeof(KlyGpuVertex), 1ull);
        z->prev_positions = kly_rhi_buffer_create(z->r->rhi, &(KlyBufferDesc){ .size = n * 16, .usage = KLY_BUFFER_STORAGE,
                                                                               .name = "zone previous positions" });
        /* the zone is drawn by the velocity pass from now on */
        if (z->prev_positions.id && !zone_make_dynamic(z)) return (KlyBuffer){ 0 };
    }
    return z->prev_positions;
}

KlyBuffer kly_renderer_zone_vertices(const KlyRenderZone *z) { return z ? z->vertices : (KlyBuffer){ 0 }; }
uint32_t kly_renderer_zone_vertex_count(const KlyRenderZone *z) {
    return z ? (uint32_t)(kly_rhi_buffer_size(z->r->rhi, z->vertices) / sizeof(KlyGpuVertex)) : 0;
}

KlyBuffer render_zone_instances(const KlyRenderZone *z, KlyRhi *rhi) {
    return z->dynamic && z->cur ? z->dyn_instances[kly_rhi_frame_slot(rhi)] : z->instances;
}

uint32_t render_zone_prev_instances(const KlyRenderZone *z, KlyRhi *rhi) {
    return z->dynamic && z->cur ? kly_rhi_buffer_bindless(rhi, z->dyn_prev[kly_rhi_frame_slot(rhi)]) : KLY_BINDLESS_NONE;
}

void render_zone_motion_sync(KlyRenderZone *z) {
    if (!z->dynamic || !z->cur) return;
    KlyRhi *rhi = z->r->rhi;
    uint64_t frame = kly_rhi_frame_index(rhi);
    zone_advance(z, frame);
    uint32_t slot = kly_rhi_frame_slot(rhi);
    if (z->dyn_written[slot] == z->dyn_rev + 1) return; /* the slot holds them already: no copy */
    size_t bytes = sizeof(KlyGpuInstance) * KLY_MAX(z->instance_count, 1u);
    memcpy(kly_rhi_buffer_map(rhi, z->dyn_instances[slot]), z->cur, bytes);
    memcpy(kly_rhi_buffer_map(rhi, z->dyn_prev[slot]), z->prev, bytes);
    z->dyn_written[slot] = z->dyn_rev + 1;
}

KlyAabb kly_renderer_zone_bounds(const KlyRenderZone *z) { return z->bounds; }

KlyRenderZoneBuffers kly_renderer_zone_buffers(const KlyRenderZone *z) {
    return (KlyRenderZoneBuffers){ z->vertices, z->clusters, z->instances, z->vertex_count, z->cluster_count, z->instance_count };
}

void kly_renderer_zone_set_bounds(KlyRenderZone *z, KlyAabb bounds) {
    z->bounds = bounds;
    for (uint32_t gi = 0; gi < z->group_count; gi++) z->group_bounds[gi] = bounds;
}

/* ---- View history ---------------------------------------------------------------------- */

KlyViewHistory *kly_view_history_create(KlyRenderer *r) {
    KLY_UNUSED(r);
    return KLY_NEW(KlyViewHistory);
}

void kly_view_history_destroy(KlyRenderer *r, KlyViewHistory *h) {
    if (!h) return;
    kly_rhi_texture_destroy(r->rhi, h->taa[0]);
    kly_rhi_texture_destroy(r->rhi, h->taa[1]);
    kly_rhi_texture_destroy(r->rhi, h->hiz);
    kly_rhi_texture_destroy(r->rhi, h->up[0]);
    kly_rhi_texture_destroy(r->rhi, h->up[1]);
    kly_rhi_buffer_destroy(r->rhi, h->exposure);
    kly_free(h);
}

void kly_view_history_reset(KlyViewHistory *h) {
    if (!h) return;
    h->frames = 0;
    h->valid = false;
    h->taa_valid = false;
    h->hiz_valid = false;
    h->exposure_valid = false;
    h->up_valid = false;
}

void kly_view_history_cut(KlyViewHistory *h) {
    if (!h) return;
    bool exposure = h->exposure_valid;
    kly_view_history_reset(h);
    h->exposure_valid = exposure;
}

uint32_t kly_view_history_frames(const KlyViewHistory *h) { return h ? h->frames : 0; }

/* ---- Single-zone culling (tests, tools) ------------------------------------------------------ */

typedef struct CullData {
    KlyRenderer *r;
    KlyRenderZone *z;
    RenderGpuView view;
    KlyCullView cv;
    KlyRgBuffer view_buf, commands, counts, slots, chunks;
    KlyRgTexture hiz;
} CullData;

static void exec_cull(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CullData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    KlyBuffer view = kly_rg_get_buffer(ctx, d->view_buf), counts = kly_rg_get_buffer(ctx, d->counts);
    kly_cmd_upload_buffer(cmd, view, 0, &d->view, sizeof d->view);
    kly_cmd_fill_buffer(cmd, counts, 0, UINT64_MAX, 0);
    KlyBarrier b = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
    kly_cmd_barriers(cmd, &b, 1);
    const KlyRenderZone *z = d->z;
    uint32_t vb = kly_rhi_buffer_bindless(rhi, view);
    CullPush pc = {
        .view = vb,
        .items = kly_rhi_buffer_bindless(rhi, z->items),
        .clusters = kly_rhi_buffer_bindless(rhi, z->clusters),
        .instances = kly_rhi_buffer_bindless(rhi, render_zone_instances(z, rhi)),
        .item_groups = kly_rhi_buffer_bindless(rhi, z->item_groups),
        .groups = kly_rhi_buffer_bindless(rhi, z->groups),
        .commands = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->slots)),
        .counts = kly_rhi_buffer_bindless(rhi, counts),
        .item_count = z->item_count,
        .flags = d->cv.flags,
        .hiz = d->hiz.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->hiz)) : KLY_BINDLESS_NONE,
        .hiz_mips = d->cv.hiz_mips,
        .zone_offset = { d->cv.zone_offset.x, d->cv.zone_offset.y, d->cv.zone_offset.z },
        .hiz_width = d->cv.hiz_width,
        .hiz_height = d->cv.hiz_height,
        .late = KLY_BINDLESS_NONE,
        .hiz_view = vb,
        .item_lods = z->item_lods.id ? kly_rhi_buffer_bindless(rhi, z->item_lods) : KLY_BINDLESS_NONE,
        .lod_groups = z->lod_groups.id ? kly_rhi_buffer_bindless(rhi, z->lod_groups) : KLY_BINDLESS_NONE,
        .lod_scale = d->cv.lod_scale,
        .placements = KLY_BINDLESS_NONE,
        .placement = KLY_BINDLESS_NONE,
        .packed = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->commands)),
        .chunks = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->chunks)),
    };
    if (!d->hiz.id) pc.flags &= ~(uint32_t)KLY_CULL_HIZ;
    kly_cmd_bind_pipeline(cmd, d->r->cull);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_dispatch(cmd, (z->item_count + 63) / 64, 1, 1);
    /* each group's drawn commands packed in item order, chunks in parallel (shaders/cull.slang) */
    KlyPipeline pack[2] = { d->r->cull_count, d->r->cull_compact };
    for (int s = 0; s < 2; s++) {
        KlyBarrier cb = { .before = KLY_RHI_ACCESS_COMPUTE_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
        kly_cmd_barriers(cmd, &cb, 1);
        kly_cmd_bind_pipeline(cmd, pack[s]);
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_dispatch(cmd, KLY_MAX(z->cull_chunks, 1u), z->group_count, 1);
    }
}

KlyCullOutputs kly_render_add_cull(KlyRenderGraph *g, KlyRenderer *r, KlyRenderZone *z, const KlyCullView *cv,
                                   KlyRgTexture hiz) {
    CullData d = { .r = r, .z = z, .cv = *cv, .hiz = hiz };
    memcpy(d.view.vp, cv->view_proj.m, sizeof d.view.vp);
    KlyFrustum f = kly_frustum_from_matrix(cv->view_proj);
    for (int i = 0; i < 6; i++) {
        d.view.planes[i][0] = f.planes[i].n.x;
        d.view.planes[i][1] = f.planes[i].n.y;
        d.view.planes[i][2] = f.planes[i].n.z;
        d.view.planes[i][3] = f.planes[i].d;
    }
    d.view_buf = kly_rg_buffer(g, "cull view", &(KlyRgBufferDesc){ sizeof(RenderGpuView) });
    d.commands = kly_rg_buffer(g, "commands", &(KlyRgBufferDesc){ (uint64_t)KLY_MAX(z->item_count, 1u) * sizeof(KlyDrawIndexedIndirect) });
    d.counts = kly_rg_buffer(g, "counts", &(KlyRgBufferDesc){ (uint64_t)KLY_MAX(z->group_count, 1u) * 4 });
    d.slots = kly_rg_buffer(g, "cull slots", &(KlyRgBufferDesc){ (uint64_t)KLY_MAX(z->item_count, 1u) * sizeof(KlyDrawIndexedIndirect) });
    d.chunks = kly_rg_buffer(g, "cull chunks", &(KlyRgBufferDesc){ (uint64_t)KLY_MAX(z->item_count, 1u) * 4 });
    KlyRgPass p = kly_rg_add_pass(g, "cull", KLY_QUEUE_COMPUTE, exec_cull, &d, sizeof d);
    kly_rg_use_buffer(g, p, d.slots, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d.chunks, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d.view_buf, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, d.counts, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    kly_rg_use_buffer(g, p, d.commands, KLY_RHI_ACCESS_COMPUTE_WRITE);
    if (hiz.id) kly_rg_use_texture(g, p, hiz, KLY_RHI_ACCESS_COMPUTE_READ);
    return (KlyCullOutputs){ d.commands, d.counts };
}

/* ---- HiZ ------------------------------------------------------------------------------------ */

typedef struct HizData {
    KlyRenderer *r;
    KlyRgTexture depth, hiz;
    uint32_t width, height, mips;
} HizData;

static void exec_hiz(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const HizData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    KlyTexture depth = kly_rg_get_texture(ctx, d->depth), hiz = kly_rg_get_texture(ctx, d->hiz);
    kly_cmd_bind_pipeline(cmd, d->r->hiz);
    uint32_t sw = d->width, sh = d->height;
    for (uint32_t m = 0; m < d->mips; m++) {
        uint32_t dw = m ? KLY_MAX(sw >> 1, 1u) : sw, dh = m ? KLY_MAX(sh >> 1, 1u) : sh;
        HizPush pc = {
            .src_texture = kly_rhi_texture_bindless(rhi, depth),
            .src_image = m ? kly_rhi_texture_storage_bindless(rhi, hiz, m - 1) : KLY_BINDLESS_NONE,
            .dst_image = kly_rhi_texture_storage_bindless(rhi, hiz, m),
            .first = m == 0,
            .src_w = sw, .src_h = sh, .dst_w = dw, .dst_h = dh,
        };
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_dispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
        KlyBarrier b = { .before = KLY_RHI_ACCESS_COMPUTE_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
        kly_cmd_barriers(cmd, &b, 1);
        sw = dw;
        sh = dh;
    }
}

void render_add_hiz_into(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth, KlyRgTexture hiz, uint32_t width,
                         uint32_t height, uint32_t mips) {
    HizData d = { .r = r, .depth = depth, .hiz = hiz, .width = width, .height = height, .mips = mips };
    KlyRgPass p = kly_rg_add_pass(g, "hiz", KLY_QUEUE_COMPUTE, exec_hiz, &d, sizeof d);
    kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_texture(g, p, hiz, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
}

KlyRgTexture kly_render_add_hiz(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth) {
    const KlyRgTextureDesc *dd = kly_rg_texture_desc(g, depth);
    if (!dd) return (KlyRgTexture){ 0 };
    uint32_t w = dd->width, h = dd->height, mips = KLY_MIN(kly_hiz_mip_count(w, h), 16u);
    KlyRgTexture hiz = kly_rg_texture(g, "hiz", &(KlyRgTextureDesc){ .format = KLY_FORMAT_R32_FLOAT, .width = w,
                                                                     .height = h, .mip_levels = mips });
    render_add_hiz_into(g, r, depth, hiz, w, h, mips);
    return hiz;
}

/* ---- World-shift composite ---------------------------------------------------------------------- */

typedef struct ShiftData {
    KlyRenderer *r;
    KlyShiftComposite c;
    KlyPipeline pipeline;
    uint32_t width, height;
} ShiftData;

static void exec_shift(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ShiftData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    ShiftPush pc = {
        .from_color = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.from_color)),
        .to_color = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.to_color)),
        .from_depth = d->c.from_depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.from_depth)) : KLY_BINDLESS_NONE,
        .to_depth = d->c.to_depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->c.to_depth)) : KLY_BINDLESS_NONE,
        .effect = (uint32_t)d->c.effect,
        .t = d->c.t,
        .center = { d->c.center.x, d->c.center.y },
        .width = d->width,
        .height = d->height,
        .sampler = kly_rhi_sampler_bindless(rhi, d->r->linear_clamp),
        .params = { d->c.params.x, d->c.params.y, d->c.params.z, d->c.params.w },
        .from_post = { 1, 1, 1, 0 },
        .to_post = { 1, 1, 1, 0 },
    };
    if (d->c.post) {
        const KlyShiftPost *in[2] = { &d->c.from_post, &d->c.to_post };
        float *out[2] = { pc.from_post, pc.to_post };
        for (int i = 0; i < 2; i++) {
            out[i][0] = in[i]->tint.x;
            out[i][1] = in[i]->tint.y;
            out[i][2] = in[i]->tint.z;
            out[i][3] = KLY_CLAMP(in[i]->desaturate, 0.0f, 1.0f);
            pc.distortion[i] = KLY_MAX(in[i]->distortion, 0.0f);
        }
    }
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

KlyRgTexture kly_render_add_shift_composite(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c) {
    const KlyRgTextureDesc *fd = kly_rg_texture_desc(g, c->from_color);
    if (!fd) return (KlyRgTexture){ 0 };
    bool linear = fd->format == RENDER_HDR_FORMAT; /* KLY_VIEW_LINEAR views */
    KlyFormat format = linear ? RENDER_HDR_FORMAT : r->color_format;
    ShiftData d = { .r = r, .c = *c, .pipeline = linear ? r->shift_hdr : r->shift, .width = fd->width, .height = fd->height };
    d.c.custom = NULL; /* not kept past the call */
    if (c->custom) {
        uint64_t h = kly_hash_str(kly_str(c->custom));
        bool found = false;
        kly_vec_foreach(RenderShiftShader, s, &r->shift_shaders) if (s->name_hash == h) d.pipeline = linear ? s->hdr : s->pipeline,
                                                                                        found = true;
        if (!found) {
            if (!r->warned_shift) kly_log_warn("render: shift composite \"%s\" is not compiled; drawing a crossfade", c->custom);
            r->warned_shift = true;
            d.c.effect = KLY_SHIFT_CROSSFADE;
        }
    }
    KlyRgTexture out = kly_rg_texture(g, "shift", &(KlyRgTextureDesc){ .format = format, .width = fd->width, .height = fd->height });
    KlyRgPass p = kly_rg_add_pass(g, "shift composite", KLY_QUEUE_GRAPHICS, exec_shift, &d, sizeof d);
    kly_rg_use_texture(g, p, c->from_color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, c->to_color, KLY_RHI_ACCESS_SHADER_READ);
    if (c->from_depth.id) kly_rg_use_texture(g, p, c->from_depth, KLY_RHI_ACCESS_SHADER_READ);
    if (c->to_depth.id) kly_rg_use_texture(g, p, c->to_depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, out, KLY_LOAD_DONT_CARE, NULL);
    return out;
}

/* shaders/shift.slang ShiftVelocityPush */
typedef struct ShiftVelocityPush {
    uint32_t from_depth, to_depth, to_velocity, view;
    uint32_t effect;
    float t;
    float center[2];
    uint32_t width, height, pad[2];
} ShiftVelocityPush;
_Static_assert(sizeof(ShiftVelocityPush) == 48, "layout shared with shaders/shift.slang");

typedef struct ShiftVelocityData {
    KlyPipeline pipeline;
    ShiftVelocityPush push;
    KlyRgTexture from_depth, to_depth, to_velocity;
    KlyRgBuffer view;
} ShiftVelocityData;

static void exec_shift_velocity(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const ShiftVelocityData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    ShiftVelocityPush pc = d->push;
    pc.from_depth = d->from_depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->from_depth)) : KLY_BINDLESS_NONE;
    pc.to_depth = d->to_depth.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->to_depth)) : KLY_BINDLESS_NONE;
    pc.to_velocity = d->to_velocity.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->to_velocity)) : KLY_BINDLESS_NONE;
    pc.view = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view));
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

KlyRgTexture kly_render_add_shift_velocity(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c) {
    const KlyRgTextureDesc *fd = kly_rg_texture_desc(g, c->from_color);
    if (!fd || !c->view_constants.id) return (KlyRgTexture){ 0 };
    uint32_t w = fd->width, h = fd->height;
    fd = NULL;
    /* custom composites move like the cross-fade */
    KlyShiftEffect e = c->custom && kly_renderer_has_shift_shader(r, c->custom) ? KLY_SHIFT_CROSSFADE : c->effect;
    ShiftVelocityData d = { .pipeline = r->shift_velocity,
                            .push = { .effect = (uint32_t)e, .t = c->t, .center = { c->center.x, c->center.y }, .width = w,
                                      .height = h },
                            .from_depth = c->from_depth, .to_depth = c->to_depth, .to_velocity = c->to_velocity,
                            .view = c->view_constants };
    KlyRgTexture out = kly_rg_texture(g, "shift velocity", &(KlyRgTextureDesc){ .format = RENDER_VELOCITY_FORMAT, .width = w,
                                                                               .height = h });
    KlyRgPass p = kly_rg_add_pass(g, "shift velocity", KLY_QUEUE_GRAPHICS, exec_shift_velocity, &d, sizeof d);
    if (c->from_depth.id) kly_rg_use_texture(g, p, c->from_depth, KLY_RHI_ACCESS_SHADER_READ);
    if (c->to_depth.id) kly_rg_use_texture(g, p, c->to_depth, KLY_RHI_ACCESS_SHADER_READ);
    if (c->to_velocity.id) kly_rg_use_texture(g, p, c->to_velocity, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_buffer(g, p, c->view_constants, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, out, KLY_LOAD_DONT_CARE, NULL);
    return out;
}

/* ---- Custom shift composites ------------------------------------------------------------- */

static const char g_shift_module[] =
    "// Klytotech world-shift composite contract (see render.h, \"Custom shift composites\").\n"
    "// A composite imports this module and defines\n"
    "//     [shader(\"fragment\")] float4 fs_composite(float4 pos : SV_Position) : SV_Target\n"
    "module kly_shift;\n"
    "\n"
    "[[vk::binding(0, 0)]] Texture2D kly_shift_textures[];\n"
    "[[vk::binding(1, 0)]] SamplerState kly_shift_samplers[];\n"
    "\n"
    "struct KlyShiftPush {\n"
    "    uint from_color, to_color, from_depth, to_depth;\n"
    "    uint effect;\n"
    "    float t;\n"
    "    float2 center;\n"
    "    uint width, height;\n"
    "    uint sampler, pad;\n"
    "    float4 params;\n"
    "    float4 from_post, to_post;\n"
    "    float4 distortion;\n"
    "};\n"
    "[[vk::push_constant]] ConstantBuffer<KlyShiftPush> kly_shift_pc;\n"
    "\n"
    "Texture2D shift_tex(uint i) { return kly_shift_textures[NonUniformResourceIndex(i)]; }\n"
    "int2 shift_clamp(int2 px) { return clamp(px, int2(0, 0), int2(int(kly_shift_pc.width) - 1, int(kly_shift_pc.height) - 1)); }\n"
    "\n"
    "// blend position, 0 = the world being left, 1 = the destination\n"
    "public float shift_t() { return saturate(kly_shift_pc.t); }\n"
    "// the effect's extra curves (file order), 0 when absent\n"
    "public float4 shift_params() { return kly_shift_pc.params; }\n"
    "// the player on screen (uv, 0..1)\n"
    "public float2 shift_center() { return kly_shift_pc.center; }\n"
    "public uint2 shift_size() { return uint2(kly_shift_pc.width, kly_shift_pc.height); }\n"
    "public float2 shift_uv(float4 pos) { return pos.xy / float2(kly_shift_pc.width, kly_shift_pc.height); }\n"
    "// each world's post (the effect's `post`, scaled by the blend): a ripple,\n"
    "// desaturation and tint, applied by the colour reads below\n"
    "float2 shift_ripple(float2 uv, float amp) {\n"
    "    float t = kly_shift_pc.t;\n"
    "    return amp * float2(sin(uv.y * 40.0 + t * 20.0), cos(uv.x * 28.0 + t * 17.0));\n"
    "}\n"
    "float4 shift_post(float4 c, float4 p) {\n"
    "    float l = dot(c.rgb, float3(0.2126, 0.7152, 0.0722));\n"
    "    return float4(lerp(c.rgb, float3(l, l, l), p.a) * p.rgb, c.a);\n"
    "}\n"
    "int2 shift_px(int2 px, float amp) {\n"
    "    if (amp <= 0.0) return px;\n"
    "    float2 size = float2(kly_shift_pc.width, kly_shift_pc.height);\n"
    "    return int2((float2(px) + 0.5) + shift_ripple((float2(px) + 0.5) / size, amp) * size);\n"
    "}\n"
    "// texel loads of either view (clamped to the image)\n"
    "public float4 from_color(int2 px) {\n"
    "    px = shift_px(px, kly_shift_pc.distortion.x);\n"
    "    return shift_post(shift_tex(kly_shift_pc.from_color).Load(int3(shift_clamp(px), 0)), kly_shift_pc.from_post);\n"
    "}\n"
    "public float4 to_color(int2 px) {\n"
    "    px = shift_px(px, kly_shift_pc.distortion.y);\n"
    "    return shift_post(shift_tex(kly_shift_pc.to_color).Load(int3(shift_clamp(px), 0)), kly_shift_pc.to_post);\n"
    "}\n"
    "// bilinear by uv (clamped)\n"
    "public float4 sample_from(float2 uv) {\n"
    "    uv += shift_ripple(uv, kly_shift_pc.distortion.x);\n"
    "    return shift_post(shift_tex(kly_shift_pc.from_color).SampleLevel(kly_shift_samplers[NonUniformResourceIndex(kly_shift_pc.sampler)], uv, 0),\n"
    "                      kly_shift_pc.from_post);\n"
    "}\n"
    "public float4 sample_to(float2 uv) {\n"
    "    uv += shift_ripple(uv, kly_shift_pc.distortion.y);\n"
    "    return shift_post(shift_tex(kly_shift_pc.to_color).SampleLevel(kly_shift_samplers[NonUniformResourceIndex(kly_shift_pc.sampler)], uv, 0),\n"
    "                      kly_shift_pc.to_post);\n"
    "}\n"
    "// device depth of either view (1 = background)\n"
    "public float from_depth(int2 px) {\n"
    "    return kly_shift_pc.from_depth == 0xffffffffu ? 1.0 : shift_tex(kly_shift_pc.from_depth).Load(int3(shift_clamp(px), 0)).r;\n"
    "}\n"
    "public float to_depth(int2 px) {\n"
    "    return kly_shift_pc.to_depth == 0xffffffffu ? 1.0 : shift_tex(kly_shift_pc.to_depth).Load(int3(shift_clamp(px), 0)).r;\n"
    "}\n";

const char *kly_render_shift_shader_module(void) { return g_shift_module; }

bool kly_renderer_shift_shader(KlyRenderer *r, const char *name, const uint32_t *spirv, size_t size) {
    if (!name || !spirv || size < 20) return false;
    KlyPipeline p = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("shift.vs_fullscreen"), .fs = { spirv, size, NULL } /* slangc names the entry point main */,
        .color_count = 1, .color_formats = { r->color_format }, .name = name });
    /* and for linear views (temporal upscaling) */
    KlyPipeline hp = p.id ? kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
                                .vs = kly_shader_embedded("shift.vs_fullscreen"), .fs = { spirv, size, NULL },
                                .color_count = 1, .color_formats = { RENDER_HDR_FORMAT }, .name = name })
                          : (KlyPipeline){ 0 };
    if (!p.id || !hp.id) {
        kly_log_error("render: shift composite \"%s\": pipeline creation failed", name);
        kly_rhi_pipeline_destroy(r->rhi, p);
        return false;
    }
    uint64_t h = kly_hash_str(kly_str(name));
    kly_vec_foreach(RenderShiftShader, s, &r->shift_shaders) {
        if (s->name_hash != h) continue;
        kly_rhi_pipeline_destroy(r->rhi, s->pipeline); /* deferred: frames in flight keep it */
        kly_rhi_pipeline_destroy(r->rhi, s->hdr);
        s->pipeline = p;
        s->hdr = hp;
        return true;
    }
    kly_vec_push(&r->shift_shaders, ((RenderShiftShader){ h, p, hp }));
    return true;
}

bool kly_renderer_has_shift_shader(const KlyRenderer *r, const char *name) {
    uint64_t h = name ? kly_hash_str(kly_str(name)) : 0;
    kly_vec_foreach(const RenderShiftShader, s, &r->shift_shaders) if (s->name_hash == h) return true;
    return false;
}

/* ---- HLOD atlas GPU bake (kly_hlod_atlas_bake_gpu) ---------------------------------- */

#define BAKE_FORMAT KLY_FORMAT_RGBA32_FLOAT

static KlyPipeline bake_pipeline(KlyRenderer *r, uint32_t handle) {
    if (!handle || handle > r->mat_shaders.len) return (KlyPipeline){ 0 };
    RenderMatShader *s = &r->mat_shaders.data[handle - 1];
    if (!s->spirv || s->failed) return (KlyPipeline){ 0 };
    if (!s->bake.id) {
        char name[96];
        snprintf(name, sizeof name, "%s:atlas bake", s->name);
        s->bake = kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
            .vs = { s->spirv, s->size, "vs_bake" }, .fs = { s->spirv, s->size, "fs_bake" }, .cull = KLY_CULL_NONE,
            .color_count = 4, .color_formats = { BAKE_FORMAT, BAKE_FORMAT, BAKE_FORMAT, BAKE_FORMAT }, .name = name });
        if (!s->bake.id) kly_log_error("render: atlas-bake pipeline of \"%s\" failed", s->name);
    }
    return s->bake;
}

bool kly_hlod_atlas_bake_gpu(KlyRenderer *r, KlyHlodAtlas *a, const KlyMaterialDesc *materials, uint32_t count,
                             const uint64_t *textures, uint32_t texture_count) {
    if (!r || !a || !a->gpu || !a->size || !a->gpu->index_count) return false;
    const KlyHlodAtlasGpuBake *gb = a->gpu;
    bool any = false;
    for (uint32_t i = 0; i < gb->range_count; i++) {
        uint32_t m = gb->ranges[i].material;
        any |= m < count && materials[m].shader && bake_pipeline(r, materials[m].shader).id;
    }
    if (!any) return false;
    KlyRhi *rhi = r->rhi;
    uint32_t size = a->size;
    KlyBuffer vb = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = sizeof(KlyAtlasBakeVertex) * gb->vertex_count,
                                                                .usage = KLY_BUFFER_STORAGE, .name = "atlas bake vertices" });
    KlyBuffer ib = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = 4ull * gb->index_count, .usage = KLY_BUFFER_INDEX,
                                                                .name = "atlas bake indices" });
    KlyBuffer table = material_table(r, materials, KLY_MAX(count, 1u), false); /* drawn right away */
    RenderGpuView zero; /* time 0, the camera at the origin */
    memset(&zero, 0, sizeof zero);
    KlyBuffer view = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = sizeof zero, .usage = KLY_BUFFER_STORAGE,
                                                                  .name = "atlas bake view" });
    KlyTexture tex[4];
    KlyBuffer rb[4];
    uint64_t bytes = (uint64_t)size * size * 16;
    bool ok = vb.id && ib.id && table.id && view.id;
    for (int k = 0; k < 4; k++) {
        tex[k] = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = BAKE_FORMAT, .width = size, .height = size,
                                                                 .usage = KLY_TEXTURE_COLOR_TARGET | KLY_TEXTURE_TRANSFER_SRC,
                                                                 .name = "atlas bake" });
        rb[k] = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = bytes, .memory = KLY_MEMORY_READBACK, .name = "atlas bake readback" });
        ok = ok && tex[k].id && rb[k].id;
    }
    RenderBakeTextures bt;
    uint32_t tex_table = ok ? render_stream_bake_table(r, textures, texture_count, &bt) : KLY_BINDLESS_NONE;
    if (!ok) memset(&bt, 0, sizeof bt);
    if (ok) {
        kly_rhi_upload_buffer_now(rhi, vb, 0, gb->vertices, sizeof(KlyAtlasBakeVertex) * gb->vertex_count);
        kly_rhi_upload_buffer_now(rhi, ib, 0, gb->indices, 4ull * gb->index_count);
        kly_rhi_upload_buffer_now(rhi, view, 0, &zero, sizeof zero);
        KlyCmd *cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
        KlyBarrier bars[4];
        for (int k = 0; k < 4; k++) bars[k] = (KlyBarrier){ .texture = tex[k], .after = KLY_RHI_ACCESS_COLOR_TARGET, .discard = true };
        kly_cmd_barriers(cmd, bars, 4);
        KlyRenderingDesc rd = { .color_count = 4 };
        for (int k = 0; k < 4; k++) rd.colors[k] = (KlyColorAttachment){ tex[k], KLY_LOAD_CLEAR, KLY_STORE_STORE, { 0, 0, 0, 0 } };
        kly_cmd_begin_rendering(cmd, &rd);
        kly_cmd_bind_index_buffer(cmd, ib, 0, false);
        /* the slack ranges first, the exact triangles over them */
        uint32_t nr = gb->range_count + gb->slack_range_count;
        for (uint32_t k = 0; k < nr; k++) {
            const KlySubmesh *rg = &gb->ranges[k < gb->slack_range_count ? gb->range_count + k : k - gb->slack_range_count];
            if (rg->material >= count || !materials[rg->material].shader) continue; /* keeps the CPU bake */
            KlyPipeline p = bake_pipeline(r, materials[rg->material].shader);
            if (!p.id) continue;
            kly_cmd_bind_pipeline(cmd, p);
            DrawPush pc = { .view = kly_rhi_buffer_bindless(rhi, view), .vertices = kly_rhi_buffer_bindless(rhi, vb),
                            .instances = KLY_BINDLESS_NONE, .materials = kly_rhi_buffer_bindless(rhi, table),
                            .material = rg->material, .sampler = kly_rhi_sampler_bindless(rhi, r->linear), .fade = 1.0f,
                            .prev_instances = KLY_BINDLESS_NONE, .prev_positions = KLY_BINDLESS_NONE, .depth = KLY_BINDLESS_NONE,
                            .textures = tex_table, .morph = KLY_BINDLESS_NONE, .attrs = KLY_BINDLESS_NONE,
                            .layer = KLY_BINDLESS_NONE, .placements = KLY_BINDLESS_NONE, .placement = KLY_BINDLESS_NONE };
            kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
            kly_cmd_draw_indexed(cmd, rg->index_count, 1, rg->first_index, 0, 0);
        }
        kly_cmd_end_rendering(cmd);
        for (int k = 0; k < 4; k++)
            bars[k] = (KlyBarrier){ .texture = tex[k], .before = KLY_RHI_ACCESS_COLOR_TARGET, .after = KLY_RHI_ACCESS_TRANSFER_READ };
        kly_cmd_barriers(cmd, bars, 4);
        for (int k = 0; k < 4; k++) kly_cmd_copy_texture_to_buffer(cmd, tex[k], 0, 0, rb[k], 0);
        KlyBarrier hb[4];
        for (int k = 0; k < 4; k++) hb[k] = (KlyBarrier){ .buffer = rb[k], .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_HOST_READ };
        kly_cmd_barriers(cmd, hb, 4);
        kly_rhi_sync_wait(rhi, kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 }));
        render_atlas_gpu_merge(a, kly_rhi_buffer_map(rhi, rb[0]), kly_rhi_buffer_map(rhi, rb[1]), kly_rhi_buffer_map(rhi, rb[2]),
                               kly_rhi_buffer_map(rhi, rb[3]));
    }
    render_stream_bake_end(r, &bt);
    for (int k = 0; k < 4; k++) {
        if (tex[k].id) kly_rhi_texture_destroy(rhi, tex[k]);
        kly_rhi_buffer_destroy(rhi, rb[k]);
    }
    KlyBuffer bufs[] = { vb, ib, table, view };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); i++) kly_rhi_buffer_destroy(rhi, bufs[i]);
    return ok;
}
