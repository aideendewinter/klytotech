/* Renderer objects: pipelines (mesh variants created on first use),
 * settings, zone upload, view histories, the single-zone culling and HiZ
 * building blocks, and the world-shift composite. View subgraphs are in
 * render_frame.c, post-processing in render_post.c. */
#include "render_internal.h"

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
    uint32_t pad[2];
    float params[4];
} ShiftPush;
_Static_assert(sizeof(ShiftPush) == 64, "layout shared with shaders/shift.slang");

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

KlyPipeline render_mesh_pipeline(KlyRenderer *r, uint32_t kind, uint32_t key) {
    KLY_ASSERT(kind < RP_COUNT && key < PK_COUNT);
    if (r->mesh[kind][key].id) return r->mesh[kind][key];
    bool ds = key & PK_DOUBLE_SIDED, mask = key & PK_ALPHA_MASK, blend = key & PK_BLEND, dither = key & PK_DITHER;
    KlyGraphicsPipelineDesc d = {
        .vs = kly_shader_embedded("forward.vs_main"),
        .cull = ds ? KLY_CULL_NONE : KLY_CULL_BACK,
        .front_face = (key & PK_FLIP) ? KLY_FRONT_CW : KLY_FRONT_CCW,
        .depth_format = r->depth_format,
    };
    char name[64];
    static const char *kinds[RP_COUNT] = { "depth", "basic", "pbr", "shadow", "mask" };
    snprintf(name, sizeof name, "%s/%s%s%s%s%s", kinds[kind], ds ? "ds" : "", mask ? "+mask" : "", blend ? "+blend" : "",
             (key & PK_FLIP) ? "+flip" : "", dither ? "+dither" : "");
    d.name = name;
    switch (kind) {
    case RP_MASK: /* selection mask: every face, no depth attachment */
        d.fs = kly_shader_embedded("forward.fs_mask");
        d.cull = KLY_CULL_NONE;
        d.depth_format = KLY_FORMAT_UNDEFINED;
        d.color_count = 1;
        d.color_formats[0] = KLY_FORMAT_RGBA8_UNORM;
        break;
    case RP_DEPTH:
    case RP_SHADOW:
        d.depth_compare = KLY_COMPARE_LESS;
        d.depth_write = true;
        if (mask || dither) d.fs = kly_shader_embedded("forward.fs_depth");
        if (kind == RP_SHADOW) {
            d.cull = KLY_CULL_NONE; /* both faces cast */
            render_shadow_bias(KLY_MAX(r->settings.shadow_quality, 1u), &d.depth_bias, &d.depth_bias_slope);
        }
        break;
    default:
        d.fs = kly_shader_embedded(kind == RP_BASIC ? "forward.fs_main" : "pbr.fs_pbr");
        d.depth_compare = KLY_COMPARE_LESS_EQUAL; /* same vertex shader as the pre-pass */
        d.color_count = 1;
        d.color_formats[0] = kind == RP_BASIC ? r->color_format : RENDER_HDR_FORMAT;
        d.blend[0] = blend ? KLY_BLEND_ALPHA : KLY_BLEND_OPAQUE;
        break;
    }
    r->mesh[kind][key] = kly_rhi_graphics_pipeline_create(r->rhi, &d);
    if (!r->mesh[kind][key].id) kly_log_error("render: pipeline %s failed", name);
    return r->mesh[kind][key];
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
    r->bc_native = kly_rhi_format_supported(rhi, KLY_FORMAT_BC1_RGBA_UNORM, KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST);
    r->cull = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded("cull.cs_cull"), .name = "cull" });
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
    r->linear = material_sampler(r);
    KlySamplerDesc clamp = { .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP, .address_w = KLY_ADDRESS_CLAMP,
                             .name = "linear clamp" };
    r->linear_clamp = kly_rhi_sampler_create(rhi, &clamp);
    clamp.min_filter = clamp.mag_filter = clamp.mip_filter = KLY_FILTER_NEAREST;
    clamp.name = "point clamp";
    r->point_clamp = kly_rhi_sampler_create(rhi, &clamp);
    bool ok = r->cull.id && r->hiz.id && r->clusters.id && r->shift.id && r->sky.id && r->taa.id && r->bloom_down.id &&
              r->bloom_up.id && r->tonemap.id && r->fxaa.id && r->outline.id && r->linear.id && r->linear_clamp.id && r->point_clamp.id;
    ok = render_effects_create(r) && ok;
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
    KlyPipeline ps[] = { r->cull, r->hiz, r->clusters, r->shift, r->sky, r->taa, r->bloom_down, r->bloom_up, r->tonemap, r->fxaa,
                         r->outline };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(ps); i++) kly_rhi_pipeline_destroy(rhi, ps[i]);
    render_effects_destroy(r);
    for (uint32_t k = 0; k < RP_COUNT; k++)
        for (uint32_t v = 0; v < PK_COUNT; v++) kly_rhi_pipeline_destroy(rhi, r->mesh[k][v]);
    kly_rhi_sampler_destroy(rhi, r->linear);
    kly_rhi_sampler_destroy(rhi, r->linear_clamp);
    kly_rhi_sampler_destroy(rhi, r->point_clamp);
    if (r->texture_live) kly_log_warn("render: %u textures still referenced at shutdown", r->texture_live);
    kly_vec_foreach(RenderTexture, t, &r->textures) if (t->tex.id) kly_rhi_texture_destroy(rhi, t->tex);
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
}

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
    if (b.id && data && size) kly_rhi_upload_buffer_now(r->rhi, b, 0, data, size);
    return b;
}

static RenderGpuMaterial gpu_material(const KlyMaterialDesc *d) {
    uint32_t mask = d->texture_mask;
    return (RenderGpuMaterial){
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
    z->item_count = b->item_count;
    z->group_count = b->group_count;
    z->vertex_count = b->vertex_count;
    z->cluster_count = b->cluster_count;
    z->instance_count = b->instance_count;
    z->bounds = b->bounds;
    z->vertices = upload(r, b->vertices, (uint64_t)b->vertex_count * sizeof(KlyGpuVertex), 0, "zone vertices");
    z->indices = upload(r, b->indices, (uint64_t)b->index_count * 4, KLY_BUFFER_INDEX, "zone indices");
    z->clusters = upload(r, b->clusters, (uint64_t)b->cluster_count * sizeof(KlyGpuCluster), 0, "zone clusters");
    z->instances = upload(r, b->instances, (uint64_t)b->instance_count * sizeof(KlyGpuInstance), 0, "zone instances");
    z->items = upload(r, b->items, (uint64_t)b->item_count * sizeof(KlyDrawItem), 0, "zone items");
    z->groups = upload(r, b->groups, (uint64_t)b->group_count * sizeof(KlyDrawGroup), 0, "zone groups");
    z->draws = upload(r, b->draws, (uint64_t)b->draw_count * sizeof(KlyDrawIndexedIndirect), KLY_BUFFER_INDIRECT, "zone draws");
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
    z->item_groups = upload(r, ig, (uint64_t)b->item_count * 4, 0, "zone item groups");
    for (uint32_t gi = 0; gi < b->group_count; gi++) ig[gi] = b->groups[gi].draw_count;
    z->draw_counts = upload(r, ig, (uint64_t)b->group_count * 4, KLY_BUFFER_INDIRECT, "zone draw counts");
    kly_free(ig);
    /* Materials referenced by groups but missing from the table draw magenta. */
    uint32_t needed = material_count;
    for (uint32_t gi = 0; gi < b->group_count; gi++) needed = KLY_MAX(needed, b->groups[gi].material + 1);
    RenderGpuMaterial *mats = KLY_NEW_ARRAY(RenderGpuMaterial, needed ? needed : 1);
    for (uint32_t m = 0; m < needed; m++) {
        if (m < material_count) {
            mats[m] = gpu_material(&materials[m]);
        } else {
            KlyMaterialDesc magenta = { .base_color = { 1, 0, 1, 1 }, .roughness = 1, .base_color_texture = KLY_BINDLESS_NONE };
            mats[m] = gpu_material(&magenta);
        }
    }
    z->material_count = needed;
    z->materials = upload(r, mats, sizeof(RenderGpuMaterial) * (needed ? needed : 1), 0, "zone materials");
    kly_free(mats);
    z->cpu_groups = KLY_NEW_ARRAY(KlyDrawGroup, b->group_count ? b->group_count : 1);
    memcpy(z->cpu_groups, b->groups, sizeof(KlyDrawGroup) * b->group_count);
    return z;
}

void kly_renderer_zone_adopt_textures(KlyRenderZone *z, const uint64_t *guids, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) kly_vec_push(&z->textures, guids[i]);
}

void kly_renderer_zone_destroy(KlyRenderer *r, KlyRenderZone *z) {
    if (!z) return;
    KlyBuffer bufs[] = { z->vertices, z->indices, z->clusters, z->instances, z->items, z->item_groups, z->groups, z->draws, z->materials,
                         z->draw_counts };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); i++) kly_rhi_buffer_destroy(r->rhi, bufs[i]);
    kly_vec_foreach(uint64_t, g, &z->textures) kly_renderer_texture_release(r, *g);
    kly_vec_free(&z->textures);
    kly_free(z->cpu_groups);
    kly_free(z->group_bounds);
    kly_free(z);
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
}

uint32_t kly_view_history_frames(const KlyViewHistory *h) { return h ? h->frames : 0; }

/* ---- Single-zone culling (tests, tools) ------------------------------------------------------ */

typedef struct CullData {
    KlyRenderer *r;
    KlyRenderZone *z;
    RenderGpuView view;
    KlyCullView cv;
    KlyRgBuffer view_buf, commands, counts;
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
        .instances = kly_rhi_buffer_bindless(rhi, z->instances),
        .item_groups = kly_rhi_buffer_bindless(rhi, z->item_groups),
        .groups = kly_rhi_buffer_bindless(rhi, z->groups),
        .commands = kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->commands)),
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
    };
    if (!d->hiz.id) pc.flags &= ~(uint32_t)KLY_CULL_HIZ;
    kly_cmd_bind_pipeline(cmd, d->r->cull);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_dispatch(cmd, (z->item_count + 63) / 64, 1, 1);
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
    KlyRgPass p = kly_rg_add_pass(g, "cull", KLY_QUEUE_COMPUTE, exec_cull, &d, sizeof d);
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
        .params = { d->c.params.x, d->c.params.y, d->c.params.z, d->c.params.w },
    };
    kly_cmd_bind_pipeline(cmd, d->r->shift);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

KlyRgTexture kly_render_add_shift_composite(KlyRenderGraph *g, KlyRenderer *r, const KlyShiftComposite *c) {
    const KlyRgTextureDesc *fd = kly_rg_texture_desc(g, c->from_color);
    if (!fd) return (KlyRgTexture){ 0 };
    ShiftData d = { .r = r, .c = *c, .width = fd->width, .height = fd->height };
    KlyRgTexture out = kly_rg_texture(g, "shift", &(KlyRgTextureDesc){ .format = r->color_format, .width = fd->width, .height = fd->height });
    KlyRgPass p = kly_rg_add_pass(g, "shift composite", KLY_QUEUE_GRAPHICS, exec_shift, &d, sizeof d);
    kly_rg_use_texture(g, p, c->from_color, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, c->to_color, KLY_RHI_ACCESS_SHADER_READ);
    if (c->from_depth.id) kly_rg_use_texture(g, p, c->from_depth, KLY_RHI_ACCESS_SHADER_READ);
    if (c->to_depth.id) kly_rg_use_texture(g, p, c->to_depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, out, KLY_LOAD_DONT_CARE, NULL);
    return out;
}
