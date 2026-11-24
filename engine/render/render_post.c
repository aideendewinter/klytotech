/* FULL-path post-processing as render graph passes: TAA (history in the
 * view's KlyViewHistory, ping-pong), bloom (downsample chain, additive
 * upsample), exposure + ACES tonemapping with optional chromatic
 * aberration, film grain and sharpening, then optional FXAA. */
#include "render_internal.h"

typedef struct PostData {
    KlyPipeline pipeline;
    PostPush push;
    KlyRgTexture src, aux, aux2;
    KlyRgBuffer view_buf;
} PostData;

static void exec_post(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const PostData *d = data;
    KlyRhi *rhi = kly_rg_rhi(ctx);
    PostPush pc = d->push;
    pc.src = kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->src));
    pc.aux = d->aux.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->aux)) : KLY_BINDLESS_NONE;
    pc.aux2 = d->aux2.id ? kly_rhi_texture_bindless(rhi, kly_rg_get_texture(ctx, d->aux2)) : KLY_BINDLESS_NONE;
    pc.view = d->view_buf.id ? kly_rhi_buffer_bindless(rhi, kly_rg_get_buffer(ctx, d->view_buf)) : KLY_BINDLESS_NONE;
    kly_cmd_bind_pipeline(cmd, d->pipeline);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    kly_cmd_draw(cmd, 3, 1, 0, 0);
}

static KlyRgPass post_pass(KlyRenderGraph *g, KlyRenderer *r, const char *name, KlyPipeline pipe, KlyRgTexture src,
                           KlyRgTexture aux, KlyRgTexture aux2, KlyRgBuffer view_buf, KlyRgTexture dst, KlyLoadOp load,
                           PostPush push) {
    const KlyRgTextureDesc *sd = kly_rg_texture_desc(g, src), *dd = kly_rg_texture_desc(g, dst);
    push.sampler = kly_rhi_sampler_bindless(r->rhi, r->linear_clamp);
    push.src_texel[0] = 1.0f / (float)sd->width;
    push.src_texel[1] = 1.0f / (float)sd->height;
    push.dst_texel[0] = 1.0f / (float)dd->width;
    push.dst_texel[1] = 1.0f / (float)dd->height;
    PostData d = { pipe, push, src, aux, aux2, view_buf };
    KlyRgPass p = kly_rg_add_pass(g, name, KLY_QUEUE_GRAPHICS, exec_post, &d, sizeof d);
    kly_rg_use_texture(g, p, src, KLY_RHI_ACCESS_SHADER_READ);
    if (aux.id) kly_rg_use_texture(g, p, aux, KLY_RHI_ACCESS_SHADER_READ);
    if (aux2.id) kly_rg_use_texture(g, p, aux2, KLY_RHI_ACCESS_SHADER_READ);
    if (view_buf.id) kly_rg_use_buffer(g, p, view_buf, KLY_RHI_ACCESS_SHADER_READ);
    kly_rg_color(g, p, 0, dst, load, NULL);
    return p;
}

#define BLOOM_LEVELS 5u

KlyRgTexture render_add_post(KlyRenderGraph *g, KlyRenderer *r, const RenderPostInput *in) {
    const KlyRenderSettings *rs = &r->settings;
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
        post_pass(g, r, "taa", r->taa, color, prev, in->depth, in->view_buf, next, KLY_LOAD_DONT_CARE, pc);
        hist->taa_valid = true;
        hist->taa_cur = ri;
        color = next;
    }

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
            PostPush pc = { .flags = i == 0, .p0 = 1.0f, .p1 = 0.5f }; /* threshold, knee */
            post_pass(g, r, "bloom down", r->bloom_down, i ? lv[i - 1] : color, none, none, no_buf, lv[i], KLY_LOAD_DONT_CARE, pc);
        }
        for (uint32_t i = count; i-- > 1;) {
            PostPush pc = { .p0 = 1.0f };
            post_pass(g, r, "bloom up", r->bloom_up, lv[i], none, none, no_buf, lv[i - 1], KLY_LOAD_LOAD, pc);
        }
        if (count) bloom = lv[0];
    }

    KlyRgTexture ldr = kly_rg_texture(g, "color", &(KlyRgTextureDesc){ .format = r->color_format, .width = w, .height = h });
    enum { TM_SRGB = 1, TM_BLOOM = 2, TM_CHROMATIC = 4, TM_GRAIN = 8, TM_SHARPEN = 16, TM_CLEAR = 32 };
    uint32_t flags = kly_format_info(r->color_format).srgb ? 0u : (uint32_t)TM_SRGB;
    if (bloom.id) flags |= TM_BLOOM;
    if (rs->chromatic_aberration) flags |= TM_CHROMATIC;
    if (rs->film_grain) flags |= TM_GRAIN;
    if (in->taa && rs->sharpening > 0) flags |= TM_SHARPEN;
    if (in->clear_background) flags |= TM_CLEAR;
    PostPush tp = { .flags = flags, .p0 = in->exposure, .p1 = 0.05f, .p2 = rs->sharpening, .frame = in->frame };
    post_pass(g, r, "tonemap", r->tonemap, color, bloom, in->clear_background ? in->depth : none,
              in->clear_background ? in->view_buf : no_buf, ldr, KLY_LOAD_DONT_CARE, tp);

    if (in->fxaa) {
        KlyRgTexture aa = kly_rg_texture(g, "fxaa", &(KlyRgTextureDesc){ .format = r->color_format, .width = w, .height = h });
        post_pass(g, r, "fxaa", r->fxaa, ldr, none, none, no_buf, aa, KLY_LOAD_DONT_CARE, (PostPush){ 0 });
        ldr = aa;
    }
    return ldr;
}
