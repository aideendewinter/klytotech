/* FULL-path post-processing as render graph passes: TAA (history in the
 * view's KlyViewHistory, ping-pong), depth of field (half-resolution
 * prepare and bokeh gather, full-resolution composite), motion blur, auto
 * exposure (render_effects.c), bloom (downsample chain, additive upsample),
 * exposure + ACES tonemapping with optional chromatic aberration, film
 * grain and sharpening, then optional FXAA. */
#include "render_internal.h"

typedef struct PostData {
    KlyPipeline pipeline;
    PostPush push;
    KlyRgTexture src, aux, aux2, aux3;
    KlyRgBuffer view_buf;
} PostData;

static void exec_post(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const PostData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    PostPush pc = d->push;
    pc.src = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->src));
    pc.aux = d->aux.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->aux)) : KLY_BINDLESS_NONE;
    pc.aux2 = d->aux2.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->aux2)) : KLY_BINDLESS_NONE;
    pc.aux3 = d->aux3.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->aux3)) : KLY_BINDLESS_NONE;
    pc.view = d->view_buf.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_buf)) : KLY_BINDLESS_NONE;
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

static KlyRgPass post_pass4(KlyRenderGraph *g, KlyRenderer *r, const char *name, KlyPipeline pipe, KlyRgTexture src,
                            KlyRgTexture aux, KlyRgTexture aux2, KlyRgTexture aux3, KlyRgBuffer view_buf, KlyRgTexture dst,
                            KlyLoadOp load, PostPush push) {
    const KlyRgTextureDesc *sd = kly_rg_texture_desc(g, src), *dd = kly_rg_texture_desc(g, dst);
    push.sampler = kly_rhi_sampler_bindless(r->rhi, r->linear_clamp);
    push.src_texel[0] = 1.0f / (float)sd->width;
    push.src_texel[1] = 1.0f / (float)sd->height;
    push.dst_texel[0] = 1.0f / (float)dd->width;
    push.dst_texel[1] = 1.0f / (float)dd->height;
    PostData d = { pipe, push, src, aux, aux2, aux3, view_buf };
    KlyRgPass p = kly_rg_add_pass(g, name, KLY_QUEUE_GRAPHICS, exec_post, &d, sizeof d);
    kly_rg_use_texture(g, p, src, KLY_RHI_ACCESS_SHADER_READ);
    if (aux.id) kly_rg_use_texture(g, p, aux, KLY_RHI_ACCESS_SHADER_READ);
    if (aux2.id) kly_rg_use_texture(g, p, aux2, KLY_RHI_ACCESS_SHADER_READ);
    if (aux3.id) kly_rg_use_texture(g, p, aux3, KLY_RHI_ACCESS_SHADER_READ);
    if (view_buf.id) kly_rg_use_buffer(g, p, view_buf, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, dst, load, NULL);
    return p;
}

static KlyRgPass post_pass(KlyRenderGraph *g, KlyRenderer *r, const char *name, KlyPipeline pipe, KlyRgTexture src,
                           KlyRgTexture aux, KlyRgTexture aux2, KlyRgBuffer view_buf, KlyRgTexture dst, KlyLoadOp load,
                           PostPush push) {
    return post_pass4(g, r, name, pipe, src, aux, aux2, (KlyRgTexture){ 0 }, view_buf, dst, load, push);
}

#define BLOOM_LEVELS 5u

KlyRgTexture render_add_post(KlyRenderGraph *g, KlyRenderer *r, const RenderPostInput *in) {
    KlyRgTexture color = in->hdr, none = { 0 };
    KlyRgBuffer no_buf = { 0 };
    uint32_t w = in->width, h = in->height;

    if (in->taa && in->history) {
        KlyViewHistory *hist = in->history;
        uint32_t wi = hist->taa_cur, ri = wi ^ 1u;
        KlyRgTextureDesc td = { .format = RENDER_HDR_FORMAT, .width = w, .height = h };
        KlyRgTexture prev = hist->taa_valid ? kly_rg_import_texture(g, "taa previous", hist->taa[ri], &td, KLY_RHI_ACCESS_SHADER_READ,
                                                                    KLY_RHI_ACCESS_SHADER_READ)
                                            : none;
        /* fully overwritten: previous contents not needed */
        KlyRgTexture next = kly_rg_import_texture(g, "taa history", hist->taa[wi], &td, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_SHADER_READ);
        PostPush pc = { .flags = prev.id ? 1u : 0u, .p0 = 0.1f, .frame = in->frame };
        post_pass4(g, r, "taa", r->taa, color, prev, in->depth, in->velocity, in->view_buf, next, KLY_LOAD_DONT_CARE, pc);
        hist->taa_valid = true;
        hist->taa_cur = ri;
        color = next;
    }

    /* depth of field: focus distance and sharp range in metres, the largest
     * blur radius scaled with the image height */
    if (in->focus.distance > 0) {
        float max_px = (in->focus.max_blur > 0 ? in->focus.max_blur : 12.0f) * (float)h / 1080.0f;
        max_px = KLY_CLAMP(max_px, 1.0f, 64.0f);
        PostPush dp = { .p0 = in->focus.distance, .p1 = in->focus.range > 0 ? in->focus.range : in->focus.distance * 0.1f,
                        .p2 = max_px, .frame = in->frame };
        uint32_t hw = KLY_MAX((w + 1) / 2, 1u), hh = KLY_MAX((h + 1) / 2, 1u);
        KlyRgTextureDesc hd = { .format = RENDER_HDR_FORMAT, .width = hw, .height = hh };
        KlyRgTexture half = kly_rg_texture(g, "dof half", &hd), blur = kly_rg_texture(g, "dof blur", &hd);
        KlyRgTexture sharp = kly_rg_texture(g, "dof", &(KlyRgTextureDesc){ .format = RENDER_HDR_FORMAT, .width = w, .height = h });
        post_pass(g, r, "dof prepare", r->dof_prepare, color, in->depth, none, in->view_buf, half, KLY_LOAD_DONT_CARE, dp);
        post_pass(g, r, "dof blur", r->dof_blur, half, none, none, in->view_buf, blur, KLY_LOAD_DONT_CARE, dp);
        post_pass(g, r, "dof composite", r->dof_composite, color, blur, in->depth, in->view_buf, sharp, KLY_LOAD_DONT_CARE, dp);
        color = sharp;
    }

    /* motion blur over half a frame's motion, at most 32 px at 1080p */
    if (in->motion_blur) {
        KlyRgTexture mb = kly_rg_texture(g, "motion blur", &(KlyRgTextureDesc){ .format = RENDER_HDR_FORMAT, .width = w, .height = h });
        PostPush mp = { .p0 = 0.5f, .p1 = KLY_MAX(32.0f * (float)h / 1080.0f, 4.0f), .frame = in->taa ? in->frame : 0u };
        post_pass4(g, r, "motion blur", r->motion_blur, color, in->depth, none, in->velocity, in->view_buf, mb,
                   KLY_LOAD_DONT_CARE, mp);
        color = mb;
    }

    bool auto_exposure = in->exposure_buf.id != 0;
    if (auto_exposure && !in->no_metering)
        render_add_exposure(g, r, color, in->depth, w, h, in->exposure_buf, in->adapt_dt, false);

    if (in->linear) { /* the view's exposure only: bloom and tonemapping follow the composites */
        KlyRgTexture ex = kly_rg_texture(g, "exposed", &(KlyRgTextureDesc){ .format = RENDER_HDR_FORMAT, .width = w, .height = h });
        PostPush ep = { .flags = auto_exposure ? 64u /* TM_AUTO */ : 0u, .p0 = in->exposure };
        KlyRgPass xp = post_pass(g, r, "expose", r->expose, color, none, none, in->view_buf, ex, KLY_LOAD_DONT_CARE, ep);
        if (auto_exposure) kly_rg_use_buffer(g, xp, in->exposure_buf, KLY_RHI_ACCESS_SHADER_READ);
        return ex;
    }
    RenderFinish fin = { .view_buf = in->view_buf, .bloom = in->bloom, .fxaa = in->fxaa, .sharpen = in->taa,
                         .clear_depth = in->clear_background ? in->depth : none, .exposure = in->exposure,
                         .exposure_buf = auto_exposure ? in->exposure_buf : no_buf, .frame = in->frame };
    return render_add_finish(g, r, color, &fin);
}

KlyRgTexture render_add_finish(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture color, const RenderFinish *in) {
    const KlyRenderSettings *rs = &r->settings;
    KlyRgTexture none = { 0 };
    KlyRgBuffer no_buf = { 0 };
    const KlyRgTextureDesc *cd = kly_rg_texture_desc(g, color);
    uint32_t w = cd->width, h = cd->height;
    cd = NULL;
    bool auto_exposure = in->exposure_buf.id != 0;

    KlyRgTexture bloom = none;
    if (in->bloom) {
        KlyRgTexture lv[BLOOM_LEVELS];
        uint32_t count = 0, lw = w, lh = h;
        while (count < BLOOM_LEVELS && lw >= 8 && lh >= 8) {
            lw = (lw + 1) / 2;
            lh = (lh + 1) / 2;
            lv[count++] = kly_rg_texture(g, "bloom", &(KlyRgTextureDesc){ .format = RENDER_HDR_FORMAT, .width = lw, .height = lh });
        }
        for (uint32_t i = 0; i < count; i++) {
            /* threshold, knee; flag 2: threshold the auto-exposed values */
            bool ae = i == 0 && auto_exposure;
            PostPush pc = { .flags = (i == 0 ? 1u : 0u) | (ae ? 2u : 0u), .p0 = 1.0f, .p1 = 0.5f };
            KlyRgPass bp = post_pass(g, r, "bloom down", r->bloom_down, i ? lv[i - 1] : color, none, none,
                                     ae ? in->view_buf : no_buf, lv[i], KLY_LOAD_DONT_CARE, pc);
            if (ae) kly_rg_use_buffer(g, bp, in->exposure_buf, KLY_RHI_ACCESS_SHADER_READ);
        }
        for (uint32_t i = count; i-- > 1;) {
            PostPush pc = { .p0 = 1.0f };
            post_pass(g, r, "bloom up", r->bloom_up, lv[i], none, none, no_buf, lv[i - 1], KLY_LOAD_LOAD, pc);
        }
        if (count) bloom = lv[0];
    }

    KlyRgTexture ldr = kly_rg_texture(g, "color", &(KlyRgTextureDesc){ .format = r->color_format, .width = w, .height = h });
    enum { TM_SRGB = 1, TM_BLOOM = 2, TM_CHROMATIC = 4, TM_GRAIN = 8, TM_SHARPEN = 16, TM_CLEAR = 32, TM_AUTO = 64 };
    uint32_t flags = kly_format_info(r->color_format).srgb ? 0u : (uint32_t)TM_SRGB;
    if (bloom.id) flags |= TM_BLOOM;
    if (rs->chromatic_aberration) flags |= TM_CHROMATIC;
    if (rs->film_grain) flags |= TM_GRAIN;
    if (in->sharpen && rs->sharpening > 0) flags |= TM_SHARPEN;
    if (in->clear_depth.id) flags |= TM_CLEAR;
    if (auto_exposure) flags |= TM_AUTO;
    PostPush tp = { .flags = flags, .p0 = in->exposure, .p1 = 0.05f, .p2 = rs->sharpening, .frame = in->frame };
    KlyRgPass tpass = post_pass(g, r, "tonemap", r->tonemap, color, bloom, in->clear_depth, in->view_buf, ldr, KLY_LOAD_DONT_CARE, tp);
    if (auto_exposure) kly_rg_use_buffer(g, tpass, in->exposure_buf, KLY_RHI_ACCESS_SHADER_READ);

    if (in->fxaa) {
        KlyRgTexture aa = kly_rg_texture(g, "fxaa", &(KlyRgTextureDesc){ .format = r->color_format, .width = w, .height = h });
        post_pass(g, r, "fxaa", r->fxaa, ldr, none, none, no_buf, aa, KLY_LOAD_DONT_CARE, (PostPush){ 0 });
        ldr = aa;
    }
    return ldr;
}

/* ---- Upscaling ---------------------------------------------------------------------------- */

/* The built-in temporal upscaler (shaders/upscale.slang fs_temporal):
 * the view's exposed linear HDR frames accumulated into the history at the
 * output size, reprojected by vo's motion (the composites' where they
 * wrote it) and depth. Returns the accumulated HDR image. */
static KlyRgTexture temporal_upscale(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture src, const KlyViewOutputs *vo,
                                     KlyViewHistory *h, uint32_t width, uint32_t height) {
    if (h->up_w != width || h->up_h != height || !h->up[0].id) {
        for (int i = 0; i < 2; i++) {
            kly_rhi_texture_destroy(r->rhi, h->up[i]);
            h->up[i] = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = RENDER_HDR_FORMAT, .width = width, .height = height,
                                                                         .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET,
                                                                         .name = "upscale history" });
        }
        h->up_w = width;
        h->up_h = height;
        h->up_valid = false;
        if (!h->up[0].id || !h->up[1].id) return (KlyRgTexture){ 0 };
    }
    uint32_t wi = h->up_cur, ri = wi ^ 1u;
    KlyRgTextureDesc td = { .format = RENDER_HDR_FORMAT, .width = width, .height = height };
    bool valid = h->up_valid && h->frames > 1; /* the view's own history is continuous */
    KlyRgTexture prev = valid ? kly_rg_import_texture(g, "upscale previous", h->up[ri], &td, KLY_RHI_ACCESS_SHADER_READ,
                                                      KLY_RHI_ACCESS_SHADER_READ)
                              : (KlyRgTexture){ 0 };
    KlyRgTexture next = kly_rg_import_texture(g, "upscale history", h->up[wi], &td, KLY_RHI_ACCESS_NONE, KLY_RHI_ACCESS_SHADER_READ);
    PostPush pc = { .flags = prev.id ? 1u : 0u, .p0 = 32.0f };
    post_pass4(g, r, "temporal upscale", r->temporal, src, prev, vo->depth, vo->velocity, vo->view_constants, next,
               KLY_LOAD_DONT_CARE, pc);
    h->up_valid = true;
    h->up_cur = ri;
    return next;
}

/* Bloom and tonemapping of a linear view's image (its exposure is applied
 * already; the grade is the view's). */
static KlyRgTexture finish_linear(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture hdr, const KlyViewOutputs *vo) {
    RenderFinish fin = { .view_buf = vo->view_constants, .bloom = vo->bloom, .fxaa = vo->fxaa, .sharpen = vo->sharpen,
                         .exposure = 1.0f, .frame = vo->frame };
    return render_add_finish(g, r, hdr, &fin);
}

static KlyRgTexture rcas(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture src) {
    const KlyRgTextureDesc *sd = kly_rg_texture_desc(g, src);
    KlyRgTextureDesc od = { .format = sd->format, .width = sd->width, .height = sd->height };
    sd = NULL;
    /* sharpening 1 = 0 stops (strongest), 0 = 2 stops */
    float stops = 2.0f * (1.0f - KLY_CLAMP(r->settings.sharpening, 0.0f, 1.0f));
    KlyRgTexture out = kly_rg_texture(g, "rcas", &od);
    post_pass(g, r, "rcas", r->rcas, src, (KlyRgTexture){ 0 }, (KlyRgTexture){ 0 }, (KlyRgBuffer){ 0 }, out, KLY_LOAD_DONT_CARE,
              (PostPush){ .p0 = stops });
    return out;
}

void kly_render_add_view_metering(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture exposed, const KlyViewOutputs *vo) {
    if (!vo || !vo->meter_later || !vo->exposure.id) return;
    const KlyRgTextureDesc *d = kly_rg_texture_desc(g, exposed);
    if (!d) return;
    uint32_t w = d->width, h = d->height;
    d = NULL;
    render_add_exposure(g, r, exposed, vo->depth, w, h, vo->exposure, vo->adapt_dt, true);
}

KlyRgTexture kly_render_add_view_upscale(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture src, const KlyViewOutputs *vo,
                                         KlyViewHistory *history, uint32_t width, uint32_t height) {
    const KlyRgTextureDesc *sd = kly_rg_texture_desc(g, src);
    if (!sd) return src;
    uint32_t in_w = sd->width, in_h = sd->height;
    sd = NULL;
    bool linear = vo && vo->linear;
    bool same = !width || !height || (in_w == width && in_h == height);
    if (same) return linear ? finish_linear(g, r, src, vo) : src;
    bool temporal = vo && history && vo->temporal && vo->depth.id && vo->view_constants.id;
    if (temporal && r->settings.upscaler == KLY_UPSCALER_PLUGIN && r->plugin.upscale) {
        KlyRgTexture shown = linear ? finish_linear(g, r, src, vo) : src; /* plugins take display values */
        KlyUpscalerInputs in = { .color = shown, .depth = vo->depth, .velocity = vo->velocity, .view_constants = vo->view_constants,
                                 .in_width = in_w, .in_height = in_h, .out_width = width, .out_height = height,
                                 .jitter_px = vo->jitter_px, .view = vo->view, .proj = vo->proj, .reset = history->frames <= 1,
                                 .sharpness = r->settings.sharpening };
        KlyRgTexture t = r->plugin.upscale(r->plugin.user, g, r, &in);
        if (t.id) return t; /* else the built-in path */
    }
    if (temporal && linear) {
        KlyRgTexture u = temporal_upscale(g, r, src, vo, history, width, height);
        if (u.id) return rcas(g, r, finish_linear(g, r, u, vo));
    }
    return kly_render_add_upscale(g, r, linear ? finish_linear(g, r, src, vo) : src, width, height);
}

KlyRgTexture kly_render_add_upscale(KlyRenderGraph *g, KlyRenderer *r, KlyRgTexture src, uint32_t width, uint32_t height) {
    const KlyRgTextureDesc *sd = kly_rg_texture_desc(g, src);
    if (!sd || !width || !height || (sd->width == width && sd->height == height)) return src;
    KlyFormat fmt = sd->format; /* copied: adding resources below moves the descriptor */
    sd = NULL;
    KlyRgTexture none = { 0 };
    KlyRgBuffer no_buf = { 0 };
    KlyRgTextureDesc od = { .format = fmt, .width = width, .height = height };
    KlyRgTexture up = kly_rg_texture(g, "upscaled", &od);
    /* the temporal paths without a view: spatial FSR */
    if (r->settings.upscaler == KLY_UPSCALER_OFF) {
        post_pass(g, r, "upscale", r->bilinear, src, none, none, no_buf, up, KLY_LOAD_DONT_CARE, (PostPush){ 0 });
        return up;
    }
    post_pass(g, r, "easu", r->easu, src, none, none, no_buf, up, KLY_LOAD_DONT_CARE, (PostPush){ 0 });
    /* sharpening 1 = 0 stops (strongest), 0 = 2 stops */
    float stops = 2.0f * (1.0f - KLY_CLAMP(r->settings.sharpening, 0.0f, 1.0f));
    KlyRgTexture sharp = kly_rg_texture(g, "rcas", &od);
    post_pass(g, r, "rcas", r->rcas, up, none, none, no_buf, sharp, KLY_LOAD_DONT_CARE, (PostPush){ .p0 = stops });
    return sharp;
}
