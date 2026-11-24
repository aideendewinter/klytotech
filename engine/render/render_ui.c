/* The game UI pass (kly/render_ui.h): atlas pages uploaded by dirty
 * rectangle, quads copied into a transient storage buffer by an upload
 * pass, then drawn as instances with one draw per run of batches sharing a
 * clip rectangle (the scissor). Pipelines are made per target format on
 * first use. World-space panels keep a persistent texture per surface. */
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render_ui.h"

#include <math.h>

_Static_assert(sizeof(KlyUiQuad) == 64, "layout shared with shaders/ui.slang");

typedef struct UiPush {
    uint32_t quads, sampler, flags, pad;
    float inv_size[2];
} UiPush;

typedef struct UiPage {
    KlyTexture tex;
    uint32_t width, height;
} UiPage;

typedef struct UiPanel {
    uint32_t surface;
    KlyTexture tex;
    uint32_t width, height;
} UiPanel;

typedef struct UiPipe {
    KlyFormat format;
    KlyPipeline pipe;
} UiPipe;

typedef KlyVec(KlyUiQuad) UiQuadVec;

struct KlyUiRenderer {
    KlyRhi *rhi;
    KlySampler sampler;
    KlyVec(UiPipe) pipes;
    KlyVec(UiPage) pages;
    KlyVec(UiPanel) panels;
    /* this frame's quad copies (passes point into them until the next frame) */
    KlyVec(UiQuadVec *) frame_quads;
    uint64_t frame;
    KlyUiStats stats;
};

KlyUiRenderer *kly_ui_renderer_create(KlyRhi *rhi) {
    KlyUiRenderer *u = KLY_NEW(KlyUiRenderer);
    u->rhi = rhi;
    u->sampler = kly_rhi_sampler_create(rhi, &(KlySamplerDesc){ .address_u = KLY_ADDRESS_CLAMP, .address_v = KLY_ADDRESS_CLAMP,
                                                                .address_w = KLY_ADDRESS_CLAMP, .name = "ui" });
    if (!u->sampler.id) {
        kly_ui_renderer_destroy(u);
        return NULL;
    }
    u->frame = UINT64_MAX;
    return u;
}

static void free_frame_quads(KlyUiRenderer *u) {
    kly_vec_foreach(UiQuadVec *, q, &u->frame_quads) {
        kly_vec_free(*q);
        kly_free(*q);
    }
    kly_vec_clear(&u->frame_quads);
}

void kly_ui_renderer_destroy(KlyUiRenderer *u) {
    if (!u) return;
    kly_vec_foreach(UiPipe, p, &u->pipes) kly_rhi_pipeline_destroy(u->rhi, p->pipe);
    kly_vec_foreach(UiPage, p, &u->pages) if (p->tex.id) kly_rhi_texture_destroy(u->rhi, p->tex);
    kly_vec_foreach(UiPanel, p, &u->panels) kly_rhi_texture_destroy(u->rhi, p->tex);
    if (u->sampler.id) kly_rhi_sampler_destroy(u->rhi, u->sampler);
    free_frame_quads(u);
    kly_vec_free(&u->frame_quads);
    kly_vec_free(&u->pipes);
    kly_vec_free(&u->pages);
    kly_vec_free(&u->panels);
    kly_free(u);
}

KlyUiStats kly_ui_renderer_stats(const KlyUiRenderer *u) {
    KlyUiStats s = u->stats;
    s.pages = 0;
    kly_vec_foreach(const UiPage, p, &u->pages) s.pages += p->tex.id != 0;
    return s;
}

static KlyPipeline pipeline(KlyUiRenderer *u, KlyFormat format) {
    kly_vec_foreach(UiPipe, p, &u->pipes) if (p->format == format) return p->pipe;
    KlyPipeline p = kly_rhi_graphics_pipeline_create(u->rhi, &(KlyGraphicsPipelineDesc){
        .vs = kly_shader_embedded("ui.vs_ui"), .fs = kly_shader_embedded("ui.fs_ui"), .color_count = 1,
        .color_formats = { format }, .blend = { KLY_BLEND_ALPHA }, .name = "ui" });
    if (!p.id) kly_log_error("render: ui pipeline failed");
    kly_vec_push(&u->pipes, ((UiPipe){ format, p }));
    return p;
}

/* ---- atlas pages ---- */

bool kly_ui_page_update(KlyUiRenderer *u, uint32_t page, uint32_t width, uint32_t height, const uint8_t *texels,
                        KlyRect dirty) {
    if (!width || !height || !texels) return false;
    while (u->pages.len <= page) kly_vec_push(&u->pages, (UiPage){ 0 });
    UiPage *p = &u->pages.data[page];
    if (p->tex.id && (p->width != width || p->height != height)) {
        kly_rhi_texture_destroy(u->rhi, p->tex);
        p->tex = (KlyTexture){ 0 };
    }
    if (!p->tex.id) {
        p->tex = kly_rhi_texture_create(u->rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = width, .height = height,
                                                                   .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST,
                                                                   .name = "ui atlas page" });
        p->width = width;
        p->height = height;
        if (!p->tex.id ||
            !kly_rhi_upload_texture_now(u->rhi, p->tex, 0, 0, texels, (uint64_t)width * height * 4, KLY_RHI_ACCESS_SHADER_READ))
            return false;
        u->stats.page_uploads++;
        u->stats.uploaded_texels += (uint64_t)width * height;
        return true;
    }
    /* clamp the rectangle to the page; empty: nothing changed */
    int32_t x0 = KLY_MAX(dirty.x, 0), y0 = KLY_MAX(dirty.y, 0);
    int32_t x1 = KLY_MIN(dirty.x + (int32_t)dirty.width, (int32_t)width), y1 = KLY_MIN(dirty.y + (int32_t)dirty.height, (int32_t)height);
    if (x1 <= x0 || y1 <= y0) return true;
    KlyRect rc = { x0, y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) };
    const uint8_t *src = texels + ((size_t)y0 * width + (size_t)x0) * 4;
    if (!kly_rhi_upload_texture_region_now(u->rhi, p->tex, 0, 0, rc, src, (uint64_t)width * 4, KLY_RHI_ACCESS_SHADER_READ,
                                           KLY_RHI_ACCESS_SHADER_READ))
        return false;
    u->stats.page_uploads++;
    u->stats.uploaded_texels += (uint64_t)rc.width * rc.height;
    return true;
}

/* ---- panels ---- */

static UiPanel *find_panel(KlyUiRenderer *u, uint32_t surface) {
    kly_vec_foreach(UiPanel, p, &u->panels) if (p->surface == surface) return p;
    return NULL;
}

uint32_t kly_ui_panel_texture(KlyUiRenderer *u, uint32_t surface, uint32_t width, uint32_t height) {
    width = KLY_MAX(width, 1u);
    height = KLY_MAX(height, 1u);
    UiPanel *p = find_panel(u, surface);
    if (p && (p->width != width || p->height != height)) {
        kly_rhi_texture_destroy(u->rhi, p->tex);
        p->tex = (KlyTexture){ 0 };
    }
    if (!p) {
        kly_vec_push(&u->panels, ((UiPanel){ .surface = surface }));
        p = &kly_vec_last(&u->panels);
    }
    if (!p->tex.id) {
        p->tex = kly_rhi_texture_create(u->rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_RGBA8_SRGB, .width = width, .height = height,
                                                                   .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_COLOR_TARGET |
                                                                            KLY_TEXTURE_TRANSFER_DST,
                                                                   .name = "ui panel" });
        p->width = width;
        p->height = height;
        /* transparent until first drawn, so a material may sample it at once */
        uint8_t *zero = kly_alloc((size_t)width * height * 4);
        memset(zero, 0, (size_t)width * height * 4);
        if (p->tex.id) kly_rhi_upload_texture_now(u->rhi, p->tex, 0, 0, zero, (uint64_t)width * height * 4, KLY_RHI_ACCESS_SHADER_READ);
        kly_free(zero);
    }
    return p->tex.id ? kly_rhi_texture_bindless(u->rhi, p->tex) : KLY_BINDLESS_NONE;
}

KlyRgTexture kly_ui_panel_target(KlyRenderGraph *g, KlyUiRenderer *u, uint32_t surface) {
    UiPanel *p = find_panel(u, surface);
    if (!p || !p->tex.id) return (KlyRgTexture){ 0 };
    KlyRgTextureDesc d = { .format = KLY_FORMAT_RGBA8_SRGB, .width = p->width, .height = p->height };
    return kly_rg_import_texture(g, "ui panel", p->tex, &d, KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_SHADER_READ);
}

void kly_ui_panel_release(KlyUiRenderer *u, uint32_t surface) {
    for (uint32_t i = 0; i < u->panels.len; i++) {
        if (u->panels.data[i].surface != surface) continue;
        kly_rhi_texture_destroy(u->rhi, u->panels.data[i].tex);
        kly_vec_swap_remove(&u->panels, i);
        return;
    }
}

/* ---- drawing ---- */

typedef struct UiDraw {
    uint32_t first, count;
    KlyRect scissor;
} UiDraw;

#define UI_MAX_DRAWS 64u

typedef struct UiPassData {
    KlyUiRenderer *u;
    const UiQuadVec *quads;
    KlyRgBuffer buf;
    KlyPipeline pipe;
    UiPush push;
    uint32_t draw_count;
    UiDraw draws[UI_MAX_DRAWS];
} UiPassData;

static void exec_upload(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const UiPassData *d = data;
    kly_cmd_upload_buffer(cmd, kly_rg_get_buffer(ctx, d->buf), 0, d->quads->data, (uint64_t)d->quads->len * sizeof(KlyUiQuad));
}

static void exec_ui(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const UiPassData *d = data;
    UiPush pc = d->push;
    pc.quads = kly_rhi_buffer_bindless(kly_rg_rhi(ctx), kly_rg_get_buffer(ctx, d->buf));
    kly_cmd_bind_pipeline(cmd, d->pipe);
    kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
    for (uint32_t i = 0; i < d->draw_count; i++) {
        kly_cmd_set_scissor(cmd, d->draws[i].scissor);
        kly_cmd_draw(cmd, 6, d->draws[i].count, 0, d->draws[i].first);
    }
}

/* Pixels whose centre lies in [a, b) along one axis, clamped to [0, size). */
static void span(float a, float b, uint32_t size, int32_t *lo, int32_t *hi) {
    float l = ceilf(a - 0.5f), h = ceilf(b - 0.5f);
    *lo = (int32_t)KLY_CLAMP(l, 0.0f, (float)size);
    *hi = (int32_t)KLY_CLAMP(h, 0.0f, (float)size);
}

void kly_render_add_ui(KlyRenderGraph *g, KlyUiRenderer *u, const KlyUiDraw *d, uint32_t surface, KlyRgTexture target,
                       bool clear) {
    u->stats.draw_calls = u->stats.quads = 0;
    const KlyRgTextureDesc *td = kly_rg_texture_desc(g, target);
    if (!td || !d) return;
    const uint32_t w = td->width, h = td->height;
    const KlyFormat format = td->format;
    td = NULL; /* invalidated by adding resources */
    uint64_t frame = kly_rhi_frame_index(u->rhi);
    if (frame != u->frame) {
        free_frame_quads(u); /* the graphs that read them have executed */
        u->frame = frame;
    }
    UiPassData pd = { .u = u };
    UiQuadVec *quads = KLY_NEW(UiQuadVec);
    kly_vec_push(&u->frame_quads, quads);
    for (uint32_t b = 0; b < d->batch_count; b++) {
        const KlyUiBatch *bt = &d->batches[b];
        if (bt->surface != surface || !bt->count || bt->first + bt->count > d->quad_count) continue;
        int32_t x0, x1, y0, y1;
        span(bt->clip[0], bt->clip[0] + bt->clip[2], w, &x0, &x1);
        span(bt->clip[1], bt->clip[1] + bt->clip[3], h, &y0, &y1);
        if (x1 <= x0 || y1 <= y0) continue;
        KlyRect sc = { x0, y0, (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) };
        uint32_t first = quads->len;
        for (uint32_t i = bt->first; i < bt->first + bt->count; i++) {
            KlyUiQuad q = d->quads[i];
            if (q.flags & KLY_UI_GLYPH) { /* atlas page -> bindless texture */
                uint32_t page = q.texture & ~0x80000000u;
                if (!(q.texture & 0x80000000u) || page >= u->pages.len || !u->pages.data[page].tex.id) {
                    q.flags = (q.flags & ~(uint32_t)KLY_UI_GLYPH) | KLY_UI_GLYPH_CELL;
                } else {
                    q.texture = kly_rhi_texture_bindless(u->rhi, u->pages.data[page].tex);
                }
            } else if ((q.flags & KLY_UI_IMAGE) && q.texture == KLY_BINDLESS_NONE) {
                continue; /* an image without a texture draws nothing */
            }
            if (!(q.x1 > q.x0) || !(q.y1 > q.y0)) continue;
            kly_vec_push(quads, q);
        }
        uint32_t count = quads->len - first;
        if (!count) continue;
        UiDraw *last = pd.draw_count ? &pd.draws[pd.draw_count - 1] : NULL;
        if (last && memcmp(&last->scissor, &sc, sizeof sc) == 0 && last->first + last->count == first) {
            last->count += count;
        } else if (pd.draw_count < UI_MAX_DRAWS) {
            pd.draws[pd.draw_count++] = (UiDraw){ first, count, sc };
        } else { /* past the cap: the whole target as the scissor keeps everything drawn */
            last->count += count;
            last->scissor = (KlyRect){ 0, 0, w, h };
        }
    }
    if (!quads->len && !clear) return;
    pd.quads = quads;
    pd.pipe = pipeline(u, format);
    pd.push = (UiPush){ .sampler = kly_rhi_sampler_bindless(u->rhi, u->sampler),
                        .flags = kly_format_info(format).srgb ? 1u : 0u,
                        .inv_size = { 1.0f / (float)w, 1.0f / (float)h } };
    if (quads->len) {
        pd.buf = kly_rg_buffer(g, "ui quads", &(KlyRgBufferDesc){ (uint64_t)quads->len * sizeof(KlyUiQuad) });
        KlyRgPass up = kly_rg_add_pass(g, "ui upload", KLY_QUEUE_GRAPHICS, exec_upload, &pd, sizeof pd);
        kly_rg_use_buffer(g, up, pd.buf, KLY_RHI_ACCESS_TRANSFER_WRITE);
    } else {
        pd.draw_count = 0;
    }
    KlyRgPass p = kly_rg_add_pass(g, "ui", KLY_QUEUE_GRAPHICS, exec_ui, &pd, sizeof pd);
    if (quads->len) kly_rg_use_buffer(g, p, pd.buf, KLY_RHI_ACCESS_SHADER_READ);
    float zero[4] = { 0, 0, 0, 0 };
    kly_rg_color(g, p, 0, target, clear ? KLY_LOAD_CLEAR : KLY_LOAD_LOAD, zero);
    u->stats.draw_calls = pd.draw_count;
    u->stats.quads = quads->len;
}
