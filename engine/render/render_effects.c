/* FULL-path effects that are not part of the basic post chain: ambient
 * occlusion (half resolution, then a bilateral blur; the lit pass reads it
 * through the view constants), volumetric fog (froxel inject and integrate
 * on compute, applied over the HDR image by depth) and auto exposure
 * (log-luminance histogram and adaptation on compute). Shaders are in
 * shaders/effects.slang; render_post.c adds depth of field and motion blur
 * with the same push layout. */
#include "render_internal.h"

#include <math.h>

/* ---- Pipelines -------------------------------------------------------------------------- */

static KlyPipeline fx_fullscreen(KlyRenderer *r, const char *fs, KlyFormat fmt, KlyBlend blend, const char *name) {
    return kly_rhi_graphics_pipeline_create(r->rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("post.vs_fullscreen"), .fs = kly_shader_embedded(fs), .color_count = 1,
        .color_formats = { fmt }, .blend = { blend }, .name = name });
}

static KlyPipeline fx_compute(KlyRenderer *r, const char *cs, const char *name) {
    return kly_rhi_compute_pipeline_create(r->rhi, &(KlyComputePipelineDesc){ .cs = kly_shader_embedded(cs), .name = name });
}

#define AO_FORMAT KLY_FORMAT_RG16_FLOAT

bool render_effects_create(KlyRenderer *r) {
    r->ao[0] = fx_fullscreen(r, "effects.fs_ao", AO_FORMAT, KLY_BLEND_OPAQUE, "gtao");
    r->ao[1] = r->ao[0]; /* SSAO is a mode of the same shader (push flag) */
    r->ao_blur = fx_fullscreen(r, "effects.fs_ao_blur", AO_FORMAT, KLY_BLEND_OPAQUE, "ao blur");
    r->fog_inject = fx_compute(r, "effects.cs_fog_inject", "fog inject");
    r->fog_integrate = fx_compute(r, "effects.cs_fog_integrate", "fog integrate");
    r->fog_apply = fx_fullscreen(r, "effects.fs_fog_apply", RENDER_HDR_FORMAT, KLY_BLEND_PREMULTIPLIED, "fog apply");
    r->exposure_histogram = fx_compute(r, "effects.cs_exposure_histogram", "exposure histogram");
    r->exposure_adapt = fx_compute(r, "effects.cs_exposure_adapt", "exposure adapt");
    r->dof_prepare = fx_fullscreen(r, "effects.fs_dof_prepare", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, "dof prepare");
    r->dof_blur = fx_fullscreen(r, "effects.fs_dof_blur", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, "dof blur");
    r->dof_composite = fx_fullscreen(r, "effects.fs_dof_composite", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, "dof composite");
    r->motion_blur = fx_fullscreen(r, "effects.fs_motion_blur", RENDER_HDR_FORMAT, KLY_BLEND_OPAQUE, "motion blur");
    return r->ao[0].id && r->ao_blur.id && r->fog_inject.id && r->fog_integrate.id && r->fog_apply.id &&
           r->exposure_histogram.id && r->exposure_adapt.id && r->dof_prepare.id && r->dof_blur.id && r->dof_composite.id &&
           r->motion_blur.id;
}

void render_effects_destroy(KlyRenderer *r) {
    KlyPipeline ps[] = { r->ao[0], r->ao_blur, r->fog_inject, r->fog_integrate, r->fog_apply, r->exposure_histogram,
                         r->exposure_adapt, r->dof_prepare, r->dof_blur, r->dof_composite, r->motion_blur };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(ps); i++) kly_rhi_pipeline_destroy(r->rhi, ps[i]);
}

/* ---- Fullscreen and compute passes ---------------------------------------------------------- */

/* Push layout of shaders/effects.slang (PostPush with an output buffer). */
typedef struct FxPush {
    uint32_t src, aux, aux2, sampler, view, flags;
    float p0, p1;
    float src_texel[2], dst_texel[2];
    float p2, p3;
    uint32_t frame, out_buf;
} FxPush;
_Static_assert(sizeof(FxPush) == 64, "layout shared with shaders/effects.slang");

typedef struct FxPass {
    KlyPipeline pipeline;
    FxPush push;
    KlyRgTexture tex[3];    /* -> src, aux, aux2 */
    KlyRgBuffer bufs[2];    /* -> src or aux when the slot's texture is 0 (see map), out_buf */
    KlyRgBuffer view_buf;
    uint32_t buf_slot;      /* 0: bufs[0] goes to src, 1: to aux */
    uint32_t groups[3];     /* compute dispatch; 0 = fullscreen triangle */
    bool clear_first;       /* compute: zero bufs[0] (bufs[1] when there is no bufs[0]) before dispatching */
} FxPass;

static uint32_t tex_index(KlyRhi *rhi, const KlyRgContext *ctx, KlyRgTexture t) {
    return t.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, t)) : KLY_BINDLESS_NONE;
}

static uint32_t buf_index(KlyRhi *rhi, const KlyRgContext *ctx, KlyRgBuffer b) {
    return b.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, b)) : KLY_BINDLESS_NONE;
}

static void exec_fx(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const FxPass *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    FxPush pc = d->push;
    pc.src = tex_index(rhi, ctx, d->tex[0]);
    pc.aux = tex_index(rhi, ctx, d->tex[1]);
    pc.aux2 = tex_index(rhi, ctx, d->tex[2]);
    if (d->bufs[0].id) {
        if (d->buf_slot == 0) pc.src = buf_index(rhi, ctx, d->bufs[0]);
        else pc.aux = buf_index(rhi, ctx, d->bufs[0]);
    }
    pc.out_buf = buf_index(rhi, ctx, d->bufs[1]);
    pc.view = buf_index(rhi, ctx, d->view_buf);
    if (d->clear_first) {
        kly_cmd_fill_buffer(cmd, kly_rg_get_buffer(ctx, d->bufs[0].id ? d->bufs[0] : d->bufs[1]), 0, UINT64_MAX, 0);
        KlyBarrier b = { .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE };
        kly_cmd_barriers(cmd, &b, 1);
    }
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    if (d->groups[0]) kly_cmd_dispatch(cmd, d->groups[0], d->groups[1], d->groups[2]);
    else kly_cmd_draw(cmd, 3, 1, 0, 0);
}

static void texel(float out[2], uint32_t w, uint32_t h) {
    out[0] = 1.0f / (float)KLY_MAX(w, 1u);
    out[1] = 1.0f / (float)KLY_MAX(h, 1u);
}

/* ---- Ambient occlusion ------------------------------------------------------------------------ */

KlyRgTexture render_ao_texture(KlyRenderGraph *g, uint32_t width, uint32_t height) {
    return kly_rg_texture(g, "ao", &(KlyRgTextureDesc){ .format = AO_FORMAT, .width = KLY_MAX((width + 1) / 2, 1u),
                                                        .height = KLY_MAX((height + 1) / 2, 1u) });
}

void render_add_ao(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture depth, KlyRgBuffer view_buf, uint32_t width,
                   uint32_t height, uint32_t mode, uint32_t frame, KlyRgTexture ao) {
    uint32_t hw = KLY_MAX((width + 1) / 2, 1u), hh = KLY_MAX((height + 1) / 2, 1u);
    KlyRgTexture raw = kly_rg_texture(g, "ao raw", &(KlyRgTextureDesc){ .format = AO_FORMAT, .width = hw, .height = hh });
    FxPass d = { .pipeline = r->ao[mode == KLY_AO_SSAO ? 1 : 0], .tex = { depth }, .view_buf = view_buf };
    d.push.flags = mode == KLY_AO_SSAO ? 1u : 0u;
    d.push.frame = frame;
    d.push.sampler = kly_rhi_sampler_bindless(r->rhi, r->point_clamp);
    texel(d.push.src_texel, width, height);
    texel(d.push.dst_texel, hw, hh);
    KlyRgPass p = kly_rg_add_pass(g, "ao", KLY_QUEUE_GRAPHICS, exec_fx, &d, sizeof d);
    kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_buffer(g, p, view_buf, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, raw, KLY_LOAD_DONT_CARE, NULL);
    FxPass b = { .pipeline = r->ao_blur, .tex = { raw } };
    texel(b.push.src_texel, hw, hh);
    texel(b.push.dst_texel, hw, hh);
    p = kly_rg_add_pass(g, "ao blur", KLY_QUEUE_GRAPHICS, exec_fx, &b, sizeof b);
    kly_rg_use_texture(g, p, raw, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, ao, KLY_LOAD_DONT_CARE, NULL);
}

/* ---- Volumetric fog ------------------------------------------------------------------------------ */

void render_fog_dims(uint32_t quality, uint32_t width, uint32_t height, uint32_t dims[4]) {
    /* high: 16 px tiles, 64 slices; low: 32 px tiles, 32 slices */
    uint32_t tile = quality >= 2 ? 16 : 32;
    dims[0] = KLY_MAX((width + tile - 1) / tile, 1u);
    dims[1] = KLY_MAX((height + tile - 1) / tile, 1u);
    dims[2] = quality >= 2 ? 64 : 32;
    dims[3] = tile;
}

KlyRgBuffer render_fog_buffer(KlyRenderGraph *g, const uint32_t dims[3]) {
    return kly_rg_buffer(g, "fog integral", &(KlyRgBufferDesc){ (uint64_t)dims[0] * dims[1] * dims[2] * 16 });
}

void render_add_fog(KlyRenderGraph *g, KlyRenderer *r, const RenderFogInput *in, KlyRgBuffer integral) {
    uint64_t size = (uint64_t)in->dims[0] * in->dims[1] * in->dims[2] * 16;
    KlyRgBuffer scatter = kly_rg_buffer(g, "fog froxels", &(KlyRgBufferDesc){ size });
    FxPass d = { .pipeline = r->fog_inject, .bufs = { { 0 }, scatter }, .view_buf = in->view_buf,
                 .groups = { (in->dims[0] + 3) / 4, (in->dims[1] + 3) / 4, (in->dims[2] + 3) / 4 } };
    d.push.frame = in->frame;
    d.push.flags = in->local_atlas.id ? 1u : 0u; /* point/spot shadows in the fog (high quality) */
    KlyRgPass p = kly_rg_add_pass(g, "fog inject", KLY_QUEUE_COMPUTE, exec_fx, &d, sizeof d);
    kly_rg_use_buffer(g, p, in->view_buf, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, scatter, KLY_RHI_ACCESS_COMPUTE_WRITE);
    if (in->sun_atlas.id) kly_rg_use_texture(g, p, in->sun_atlas, KLY_RHI_ACCESS_COMPUTE_READ);
    if (in->local_atlas.id) {
        kly_rg_use_texture(g, p, in->local_atlas, KLY_RHI_ACCESS_COMPUTE_READ);
        kly_rg_use_buffer(g, p, in->tiles, KLY_RHI_ACCESS_COMPUTE_READ);
    }
    if (in->lights.id) {
        kly_rg_use_buffer(g, p, in->lights, KLY_RHI_ACCESS_COMPUTE_READ);
        kly_rg_use_buffer(g, p, in->cluster_counts, KLY_RHI_ACCESS_COMPUTE_READ);
        kly_rg_use_buffer(g, p, in->cluster_indices, KLY_RHI_ACCESS_COMPUTE_READ);
    }
    FxPass it = { .pipeline = r->fog_integrate, .bufs = { scatter, integral }, .view_buf = in->view_buf,
                  .groups = { (in->dims[0] + 7) / 8, (in->dims[1] + 7) / 8, 1 } };
    p = kly_rg_add_pass(g, "fog integrate", KLY_QUEUE_COMPUTE, exec_fx, &it, sizeof it);
    kly_rg_use_buffer(g, p, in->view_buf, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, scatter, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, integral, KLY_RHI_ACCESS_COMPUTE_WRITE);
}

void render_add_fog_apply(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture hdr, KlyRgTexture depth, KlyRgBuffer view_buf,
                          KlyRgBuffer fog) {
    FxPass d = { .pipeline = r->fog_apply, .tex = { { 0 }, depth }, .bufs = { fog }, .view_buf = view_buf };
    KlyRgPass p = kly_rg_add_pass(g, "fog apply", KLY_QUEUE_GRAPHICS, exec_fx, &d, sizeof d);
    kly_rg_use_buffer(g, p, fog, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_buffer(g, p, view_buf, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, hdr, KLY_LOAD_LOAD, NULL);
}

/* ---- Auto exposure ---------------------------------------------------------------------------------- */

void render_add_exposure(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture hdr, KlyRgTexture depth, uint32_t width,
                         uint32_t height, KlyRgBuffer state, float dt, bool exposed) {
    KlyRgBuffer hist = kly_rg_buffer(g, "exposure histogram", &(KlyRgBufferDesc){ RENDER_EXPOSURE_BINS * 4 });
    /* every second pixel each way: 16x16 threads cover 32x32 pixels; the
     * depth weights them (the sky barely counts, the centre most) */
    FxPass h = { .pipeline = r->exposure_histogram, .tex = { hdr, depth }, .bufs = { { 0 }, hist },
                 .groups = { (width + 31) / 32, (height + 31) / 32, 1 }, .clear_first = true };
    texel(h.push.src_texel, width, height);
    KlyRgPass p = kly_rg_add_pass(g, "exposure histogram", KLY_QUEUE_COMPUTE, exec_fx, &h, sizeof h);
    kly_rg_use_texture(g, p, hdr, KLY_RHI_ACCESS_COMPUTE_READ);
    if (depth.id) kly_rg_use_texture(g, p, depth, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, hist, KLY_RHI_ACCESS_TRANSFER_WRITE | KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
    /* p0 = seconds to adapt over (< 0: snap), p1 / p2 = adaptation rates
     * towards a brighter / darker exposure (eyes open up slower) */
    FxPass a = { .pipeline = r->exposure_adapt, .bufs = { hist, state }, .buf_slot = 1, .groups = { 1, 1, 1 } };
    a.push.p0 = dt;
    a.push.p1 = 1.5f;
    a.push.p2 = 3.0f;
    a.push.p3 = exposed ? 1.0f : 0.0f; /* the histogram is of exposed values: divide by the exposure */
    p = kly_rg_add_pass(g, "exposure adapt", KLY_QUEUE_COMPUTE, exec_fx, &a, sizeof a);
    kly_rg_use_buffer(g, p, hist, KLY_RHI_ACCESS_COMPUTE_READ);
    kly_rg_use_buffer(g, p, state, KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE);
}
