/* Texture residency keyed by asset GUID (reference counted, see render.h):
 * blocking whole-chain uploads, or streaming (mips by screen-space need
 * within a budget, uploaded on the transfer queue into a new image that a
 * residency table publishes once it is done), and the CPU fallback for
 * block-compressed formats the device can't sample: BC1/BC3/BC4/BC5 decode
 * to RGBA8; BC6H/BC7 become a placeholder. */
#include "render_internal.h"

#include <stdatomic.h>
#include <stdlib.h>

/* ---- BCn decode --------------------------------------------------------------------- */

static void rgb565(uint16_t c, uint8_t out[3]) {
    uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    out[0] = (uint8_t)((r << 3) | (r >> 2));
    out[1] = (uint8_t)((g << 2) | (g >> 4));
    out[2] = (uint8_t)((b << 3) | (b >> 2));
}

/* Colour block (BC1 layout): 16 RGBA texels. BC2/3 colour blocks always
 * use the four-colour mode. */
static void decode_color(const uint8_t *b, bool four_only, uint8_t out[16][4]) {
    uint16_t c0 = (uint16_t)(b[0] | (b[1] << 8)), c1 = (uint16_t)(b[2] | (b[3] << 8));
    uint8_t pal[4][4];
    rgb565(c0, pal[0]);
    rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = 255;
    if (c0 > c1 || four_only) {
        for (int k = 0; k < 3; k++) {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k] + 1) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int k = 0; k < 3; k++) pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
        pal[2][3] = 255;
        pal[3][0] = pal[3][1] = pal[3][2] = pal[3][3] = 0;
    }
    uint32_t bits = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    for (int i = 0; i < 16; i++) memcpy(out[i], pal[(bits >> (2 * i)) & 3], 4);
}

/* Single-channel block (BC4 layout, also BC3 alpha and BC5 channels). */
static void decode_channel(const uint8_t *b, uint8_t out[16]) {
    uint32_t a0 = b[0], a1 = b[1];
    uint8_t pal[8] = { (uint8_t)a0, (uint8_t)a1 };
    if (a0 > a1) {
        for (int i = 1; i < 7; i++) pal[i + 1] = (uint8_t)(((7 - i) * a0 + i * a1 + 3) / 7);
    } else {
        for (int i = 1; i < 5; i++) pal[i + 1] = (uint8_t)(((5 - i) * a0 + i * a1 + 2) / 5);
        pal[6] = 0;
        pal[7] = 255;
    }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= (uint64_t)b[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = pal[(bits >> (3 * i)) & 7];
}

bool kly_bc_decode_rgba8(KlyFormat f, const void *blocks, uint32_t w, uint32_t h, uint8_t *out) {
    uint32_t bpb;
    switch (f) {
    case KLY_FORMAT_BC1_RGBA_UNORM: case KLY_FORMAT_BC1_RGBA_SRGB: case KLY_FORMAT_BC4_UNORM: bpb = 8; break;
    case KLY_FORMAT_BC3_UNORM: case KLY_FORMAT_BC3_SRGB: case KLY_FORMAT_BC5_UNORM: bpb = 16; break;
    default: return false;
    }
    const uint8_t *src = blocks;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (uint32_t by = 0; by < bh; by++) {
        for (uint32_t bx = 0; bx < bw; bx++, src += bpb) {
            uint8_t px[16][4];
            uint8_t ch[16], ch2[16];
            switch (f) {
            case KLY_FORMAT_BC1_RGBA_UNORM: case KLY_FORMAT_BC1_RGBA_SRGB: decode_color(src, false, px); break;
            case KLY_FORMAT_BC3_UNORM: case KLY_FORMAT_BC3_SRGB:
                decode_color(src + 8, true, px);
                decode_channel(src, ch);
                for (int i = 0; i < 16; i++) px[i][3] = ch[i];
                break;
            case KLY_FORMAT_BC4_UNORM:
                decode_channel(src, ch);
                for (int i = 0; i < 16; i++) px[i][0] = ch[i], px[i][1] = px[i][2] = 0, px[i][3] = 255;
                break;
            default: /* BC5 */
                decode_channel(src, ch);
                decode_channel(src + 8, ch2);
                for (int i = 0; i < 16; i++) px[i][0] = ch[i], px[i][1] = ch2[i], px[i][2] = 0, px[i][3] = 255;
                break;
            }
            for (uint32_t y = 0; y < 4; y++) {
                for (uint32_t x = 0; x < 4; x++) {
                    uint32_t ix = bx * 4 + x, iy = by * 4 + y;
                    if (ix < w && iy < h) memcpy(&out[((size_t)iy * w + ix) * 4], px[y * 4 + x], 4);
                }
            }
        }
    }
    return true;
}

/* ---- Residency ----------------------------------------------------------------------- */

static KlyTexture create_upload(KlyRenderer *r, KlyFormat fmt, uint32_t w, uint32_t h, uint32_t mips,
                                const void *const *data, const uint64_t *sizes, const char *name) {
    KlyTexture t = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = fmt, .width = w, .height = h,
                                                                      .mip_levels = mips,
                                                                      .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST,
                                                                      .name = name });
    if (t.id && !kly_rhi_upload_texture_mips_now(r->rhi, t, data, sizes, mips, KLY_RHI_ACCESS_SHADER_READ)) {
        kly_rhi_texture_destroy(r->rhi, t);
        t.id = 0;
    }
    return t;
}

static KlyFormat decoded_format(KlyFormat f) {
    return kly_format_info(f).srgb ? KLY_FORMAT_RGBA8_SRGB : KLY_FORMAT_RGBA8_UNORM;
}

static KlyTexture texture_from(KlyRenderer *r, const KlyRenderTextureDesc *d) {
    if (!d || !d->width || !d->height || !d->mip_count || !d->mips) return (KlyTexture){ 0 };
    /* Texture quality drops the largest mips (never the last one). */
    uint32_t skip = r->settings.texture_quality == 0 ? 2 : r->settings.texture_quality == 1 ? 1 : 0;
    skip = KLY_MIN(skip, d->mip_count - 1);
    uint32_t mips = KLY_MIN(d->mip_count - skip, 16u);
    uint32_t w = KLY_MAX(d->width >> skip, 1u), h = KLY_MAX(d->height >> skip, 1u);
    const void *data[16];
    uint64_t sizes[16];
    for (uint32_t m = 0; m < mips; m++) {
        data[m] = d->mips[m + skip].data;
        sizes[m] = d->mips[m + skip].size;
        if (!data[m]) return (KlyTexture){ 0 };
    }
    KlyFormatInfo fi = kly_format_info(d->format);
    if (!fi.compressed || kly_rhi_format_supported(r->rhi, d->format, KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST))
        return create_upload(r, d->format, w, h, mips, data, sizes, d->name);
    /* No BCn sampling on this device: decode on the CPU, or fall back. */
    uint8_t *decoded[16] = { 0 };
    bool ok = true;
    for (uint32_t m = 0; m < mips && ok; m++) {
        uint32_t mw = KLY_MAX(w >> m, 1u), mh = KLY_MAX(h >> m, 1u);
        decoded[m] = kly_alloc((size_t)mw * mh * 4);
        ok = sizes[m] >= kly_format_mip_bytes(d->format, w, h, m) && kly_bc_decode_rgba8(d->format, data[m], mw, mh, decoded[m]);
        data[m] = decoded[m];
        sizes[m] = (uint64_t)mw * mh * 4;
    }
    KlyTexture t = { 0 };
    if (ok) {
        t = create_upload(r, decoded_format(d->format), w, h, mips, data, sizes, d->name);
    } else {
        if (!r->warned_bc) {
            kly_log_warn("render: the device can't sample %s textures; using a grey placeholder (re-cook as BC1-5 or RGBA8)",
                         d->format == KLY_FORMAT_BC6H_UFLOAT ? "BC6H" : "BC7");
            r->warned_bc = true;
        }
        static const uint8_t grey[4] = { 128, 128, 128, 255 };
        const void *g[1] = { grey };
        uint64_t gs[1] = { 4 };
        t = create_upload(r, fi.srgb ? KLY_FORMAT_RGBA8_SRGB : KLY_FORMAT_RGBA8_UNORM, 1, 1, 1, g, gs, d->name);
    }
    for (uint32_t m = 0; m < mips; m++) kly_free(decoded[m]);
    return t;
}

/* ---- Streaming ------------------------------------------------------------------------ */

#define STREAM_TAIL_PX 128u

static uint64_t level_bytes(const RenderTexture *t, uint32_t first) {
    uint64_t n = 0;
    for (uint32_t m = first; m < t->mips; m++) n += kly_format_mip_bytes(t->format, t->width, t->height, m);
    return n;
}

/* The first mip whose size is at most STREAM_TAIL_PX: always resident. */
static uint32_t tail_mip(const RenderTexture *t) {
    uint32_t m = 0, size = KLY_MAX(t->width, t->height);
    while (m + 1 < t->mips && (size >> m) > STREAM_TAIL_PX) m++;
    return m;
}

/* The largest mip not bigger than the need (pixels across on screen). */
static uint32_t need_mip(const RenderTexture *t, float need) {
    uint32_t tail = tail_mip(t);
    if (!(need > 0)) return tail;
    float size = (float)KLY_MAX(t->width, t->height);
    uint32_t m = 0;
    while (m < tail && size / (float)(1u << (m + 1)) >= need) m++;
    return m;
}

static void release_source(RenderTexture *t) {
    if (t->source.release) t->source.release(t->source.user);
    t->source = (KlyTextureSource){ 0 };
    kly_free(t->owned);
    t->owned = NULL;
}

/* A streamed texture with nothing on the GPU yet. Takes over desc->source
 * (released on failure too). */
static bool stream_create(KlyRenderer *r, RenderTexture *t, const KlyRenderTextureDesc *d) {
    if (d && d->source) t->source = *d->source;
    if (!d || !d->width || !d->height || !d->mip_count || (!d->mips && !d->source)) return false;
    uint32_t skip = r->settings.texture_quality == 0 ? 2 : r->settings.texture_quality == 1 ? 1 : 0;
    skip = KLY_MIN(skip, d->mip_count - 1);
    t->streamed = true;
    t->src_format = d->format;
    t->skip = skip;
    t->mips = KLY_MIN(d->mip_count - skip, 16u);
    t->width = KLY_MAX(d->width >> skip, 1u);
    t->height = KLY_MAX(d->height >> skip, 1u);
    t->resident = t->mips;
    KlyFormatInfo fi = kly_format_info(d->format);
    t->format = d->format;
    if (fi.compressed && !kly_rhi_format_supported(r->rhi, d->format, KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST)) {
        if (d->format == KLY_FORMAT_BC6H_UFLOAT || d->format == KLY_FORMAT_BC7_UNORM || d->format == KLY_FORMAT_BC7_SRGB) {
            if (!r->warned_bc) {
                kly_log_warn("render: the device can't sample %s textures; using a grey placeholder (re-cook as BC1-5 or RGBA8)",
                             d->format == KLY_FORMAT_BC6H_UFLOAT ? "BC6H" : "BC7");
                r->warned_bc = true;
            }
            static const uint8_t grey[4] = { 128, 128, 128, 255 };
            release_source(t);
            t->format = fi.srgb ? KLY_FORMAT_RGBA8_SRGB : KLY_FORMAT_RGBA8_UNORM;
            t->width = t->height = t->mips = t->resident = 1;
            t->skip = 0;
            t->owned = kly_alloc(16);
            memcpy(t->owned, grey, 4);
            t->owned_size[0] = 4;
            return true;
        }
        t->decode = true;
        t->format = decoded_format(d->format);
    }
    if (!d->source) {
        uint64_t total = 0;
        for (uint32_t m = 0; m < t->mips; m++) {
            if (!d->mips[m + skip].data) return false;
            t->owned_off[m] = total;
            t->owned_size[m] = d->mips[m + skip].size;
            total = KLY_ALIGN_UP(total + d->mips[m + skip].size, 16ull);
        }
        t->owned = kly_alloc((size_t)KLY_MAX(total, 16ull));
        for (uint32_t m = 0; m < t->mips; m++) memcpy(t->owned + t->owned_off[m], d->mips[m + skip].data, (size_t)t->owned_size[m]);
    }
    return true;
}

/* ---- the loader threads ----
 * Every thread takes the oldest queued load; a load only touches its own
 * staging buffer, and the main thread publishes finished loads in texture
 * order, so the thread count never changes what is loaded. */

static void load_run(StreamLoad *l) {
    bool ok = true;
    for (uint32_t m = 0; m < l->count && ok; m++) {
        uint32_t mip = l->first + m;
        KlyTextureMip src;
        if (l->owned) {
            src = (KlyTextureMip){ l->owned + l->owned_off[mip], l->owned_size[mip] };
        } else {
            ok = l->source.mip && l->source.mip(l->source.user, l->skip + mip, &src) && src.data;
            if (!ok) break;
        }
        if (l->decode) {
            uint32_t mw = KLY_MAX(l->width >> mip, 1u), mh = KLY_MAX(l->height >> mip, 1u);
            ok = src.size >= kly_format_mip_bytes(l->src_format, l->width, l->height, mip) &&
                 kly_bc_decode_rgba8(l->src_format, src.data, mw, mh, l->dst + l->dst_off[m]);
        } else {
            ok = src.size >= l->dst_size[m];
            if (ok) memcpy(l->dst + l->dst_off[m], src.data, (size_t)l->dst_size[m]); /* page faults land here, not on the main thread */
        }
    }
    atomic_store(&l->state, ok ? LOAD_DONE : LOAD_FAILED);
}

static void loader_main(void *arg) {
    KlyRenderer *r = arg;
    kly_mutex_lock(&r->load_lock);
    for (;;) {
        while (!r->load_head && !r->loader_quit) kly_cond_wait(&r->load_cond, &r->load_lock);
        if (!r->load_head) break;
        StreamLoad *l = r->load_head;
        r->load_head = l->next;
        if (!r->load_head) r->load_tail = NULL;
        atomic_store(&l->state, LOAD_RUNNING);
        kly_mutex_unlock(&r->load_lock);
        load_run(l);
        kly_mutex_lock(&r->load_lock);
        kly_cond_broadcast(&r->load_cond);
    }
    kly_mutex_unlock(&r->load_lock);
}

static void loader_submit(KlyRenderer *r, StreamLoad *l) {
    if (!r->loader_started) {
        kly_mutex_init(&r->load_lock);
        kly_cond_init(&r->load_cond);
        r->loader_count = 0;
        for (uint32_t i = 0; i < KLY_MAX(r->loaders_wanted, 1u); i++) {
            if (!kly_thread_start(&r->loaders[r->loader_count], "kly-texture-loader", loader_main, r, KLY_THREAD_PRIORITY_LOW))
                break;
            r->loader_count++;
        }
        r->loader_started = r->loader_count > 0;
        if (!r->loader_started) { /* no thread: load here */
            kly_cond_destroy(&r->load_cond);
            kly_mutex_destroy(&r->load_lock);
            load_run(l);
            return;
        }
    }
    kly_mutex_lock(&r->load_lock);
    l->next = NULL;
    if (r->load_tail) r->load_tail->next = l;
    else r->load_head = l;
    r->load_tail = l;
    kly_cond_broadcast(&r->load_cond);
    kly_mutex_unlock(&r->load_lock);
}

/* Waits until the loader is done with l (texture release: its source goes). */
static void load_wait(KlyRenderer *r, StreamLoad *l) {
    if (!r->loader_started) return;
    kly_mutex_lock(&r->load_lock);
    while (atomic_load(&l->state) < LOAD_DONE) kly_cond_wait(&r->load_cond, &r->load_lock);
    kly_mutex_unlock(&r->load_lock);
}

static void load_drop(KlyRenderer *r, RenderTexture *t) {
    if (!t->load) return;
    load_wait(r, t->load);
    kly_free(t->load);
    t->load = NULL;
    kly_rhi_buffer_destroy(r->rhi, t->load_buf);
    t->load_buf = (KlyBuffer){ 0 };
}

void render_stream_loader_stop(KlyRenderer *r) {
    if (!r->loader_started) return;
    kly_mutex_lock(&r->load_lock);
    r->loader_quit = true;
    kly_cond_broadcast(&r->load_cond);
    kly_mutex_unlock(&r->load_lock);
    for (uint32_t i = 0; i < r->loader_count; i++) kly_thread_join(&r->loaders[i]);
    r->loader_count = 0;
    kly_cond_destroy(&r->load_cond);
    kly_mutex_destroy(&r->load_lock);
    r->loader_started = false;
}

/* Starts reading mips [first, mips) into a staging buffer on the loader. */
static bool stream_start_load(KlyRenderer *r, RenderTexture *t, uint32_t first) {
    StreamLoad *l = KLY_NEW(StreamLoad);
    l->source = t->source;
    l->owned = t->owned;
    memcpy(l->owned_off, t->owned_off, sizeof l->owned_off);
    memcpy(l->owned_size, t->owned_size, sizeof l->owned_size);
    l->format = t->format;
    l->src_format = t->src_format;
    l->decode = t->decode;
    l->width = t->width;
    l->height = t->height;
    l->skip = t->skip;
    l->first = first;
    l->count = t->mips - first;
    uint64_t total = 0;
    for (uint32_t m = 0; m < l->count; m++) {
        l->dst_off[m] = total;
        l->dst_size[m] = kly_format_mip_bytes(t->format, t->width, t->height, first + m);
        total = KLY_ALIGN_UP(total + l->dst_size[m], 16ull);
    }
    t->load_buf = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = KLY_MAX(total, 16ull), .memory = KLY_MEMORY_UPLOAD,
                                                                   .name = "texture staging" });
    l->dst = t->load_buf.id ? kly_rhi_buffer_map(r->rhi, t->load_buf) : NULL;
    if (!l->dst) {
        kly_rhi_buffer_destroy(r->rhi, t->load_buf);
        t->load_buf = (KlyBuffer){ 0 };
        kly_free(l);
        return false;
    }
    t->load = l;
    loader_submit(r, l);
    return true;
}

/* Records the copy of a finished load into a new image (transfer queue). */
static bool stream_record_load(KlyRenderer *r, KlyCmd *cmd, RenderTexture *t) {
    StreamLoad *l = t->load;
    KlyTexture nt = kly_rhi_texture_create(r->rhi, &(KlyTextureDesc){ .format = t->format, .width = KLY_MAX(t->width >> l->first, 1u),
                                                                        .height = KLY_MAX(t->height >> l->first, 1u),
                                                                        .mip_levels = l->count,
                                                                        .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST,
                                                                        .name = "streamed texture" });
    if (!nt.id) return false;
    KlyBarrier b = { .texture = nt, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true };
    kly_cmd_barriers(cmd, &b, 1);
    for (uint32_t m = 0; m < l->count; m++) kly_cmd_copy_buffer_to_texture(cmd, t->load_buf, l->dst_off[m], nt, m, 0);
    b = (KlyBarrier){ .texture = nt, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_SHADER_READ };
    kly_cmd_barriers(cmd, &b, 1);
    t->pending = nt;
    t->pending_mip = l->first;
    t->pending_staging = t->load_buf;
    t->load_buf = (KlyBuffer){ 0 };
    kly_free(l);
    t->load = NULL;
    return true;
}

static bool table_fit(KlyRenderer *r) {
    uint32_t need = KLY_MAX(r->textures.len, 1u);
    while (r->table.len < r->textures.len) kly_vec_push(&r->table, KLY_BINDLESS_NONE);
    if (need <= r->table_cap) return true;
    uint32_t cap = KLY_MAX(r->table_cap * 2, KLY_MAX(need, 64u));
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) {
        kly_rhi_buffer_destroy(r->rhi, r->table_bufs[i]);
        r->table_bufs[i] = (KlyBuffer){ 0 };
    }
    for (uint32_t i = 0; i < kly_rhi_info(r->rhi)->frames_in_flight; i++) {
        r->table_bufs[i] = kly_rhi_buffer_create(r->rhi, &(KlyBufferDesc){ .size = (uint64_t)cap * 4, .usage = KLY_BUFFER_STORAGE,
                                                                            .memory = KLY_MEMORY_UPLOAD,
                                                                            .name = "texture residency" });
        if (!r->table_bufs[i].id) return false;
    }
    r->table_cap = cap;
    return true;
}

typedef struct StreamOrder {
    float need;
    uint32_t slot;
} StreamOrder;

static int by_need_asc(const void *a, const void *b) {
    const StreamOrder *x = a, *y = b;
    if (x->need != y->need) return x->need < y->need ? -1 : 1;
    return x->slot < y->slot ? -1 : x->slot > y->slot;
}

void render_stream_update(KlyRenderer *r, KlyRenderGraph *g) {
    if (!r->streaming) return;
    KlyRhi *rhi = r->rhi;
    uint64_t frame = kly_rhi_frame_index(rhi) + 1;
    if (r->stream_frame == frame) {
        kly_rg_wait(g, r->stream_wait);
        return;
    }
    r->stream_frame = frame;
    if (!table_fit(r)) return;
    /* publish finished uploads */
    for (uint32_t i = 0; i < r->textures.len; i++) {
        RenderTexture *t = &r->textures.data[i];
        t->need = KLY_MAX(t->need_next, t->need_floor);
        t->need_next = 0;
        if (!t->streamed || !t->pending.id || !kly_rhi_sync_done(rhi, t->pending_sync)) continue;
        kly_rhi_texture_destroy(rhi, t->tex);
        t->tex = t->pending;
        t->resident = t->pending_mip;
        t->pending = (KlyTexture){ 0 };
        kly_rhi_buffer_destroy(rhi, t->pending_staging);
        t->pending_staging = (KlyBuffer){ 0 };
        r->table.data[i] = kly_rhi_texture_bindless(rhi, t->tex);
        if (t->pending_sync.value > r->stream_wait.value) r->stream_wait = t->pending_sync;
    }
    /* wanted mips by need, then the budget: the least needed give up mips first */
    StreamOrder *order = KLY_NEW_ARRAY(StreamOrder, r->textures.len ? r->textures.len : 1);
    uint32_t n = 0;
    uint64_t total = 0;
    for (uint32_t i = 0; i < r->textures.len; i++) {
        RenderTexture *t = &r->textures.data[i];
        if (!t->streamed || !t->refs) continue;
        t->wanted = need_mip(t, t->need);
        total += level_bytes(t, t->wanted);
        order[n++] = (StreamOrder){ t->need, i };
    }
    if (n > 1) qsort(order, n, sizeof *order, by_need_asc);
    for (bool changed = true; total > r->texture_budget && changed;) {
        changed = false;
        for (uint32_t k = 0; k < n && total > r->texture_budget; k++) {
            RenderTexture *t = &r->textures.data[order[k].slot];
            if (t->wanted >= tail_mip(t)) continue;
            total -= level_bytes(t, t->wanted) - level_bytes(t, t->wanted + 1);
            t->wanted++;
            changed = true;
        }
    }
    /* finished loads (read on the loader thread): copied on the transfer queue */
    KlyCmd *cmd = NULL;
    uint32_t *started_slots = KLY_NEW_ARRAY(uint32_t, r->textures.len ? r->textures.len : 1);
    uint32_t ns = 0;
    for (uint32_t i = 0; i < r->textures.len; i++) {
        RenderTexture *t = &r->textures.data[i];
        if (!t->load) continue;
        uint32_t st = atomic_load(&t->load->state);
        if (st == LOAD_FAILED) {
            load_drop(r, t);
            continue;
        }
        if (st != LOAD_DONE) continue;
        if (!cmd) cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_TRANSFER);
        if (stream_record_load(r, cmd, t)) started_slots[ns++] = i;
        else load_drop(r, t);
    }
    /* new loads: downgrades (they free memory) first, then by need, most first */
    uint64_t started = 0;
    uint32_t nl = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t k = n; k-- > 0;) {
            RenderTexture *t = &r->textures.data[order[k].slot];
            if (t->pending.id || t->load || t->wanted == t->resident) continue;
            bool down = t->resident < t->mips && t->wanted > t->resident;
            if (down != (pass == 0)) continue;
            uint64_t bytes = level_bytes(t, t->wanted);
            if (nl && started + bytes > r->upload_budget) continue;
            if (!stream_start_load(r, t, t->wanted)) continue;
            started += bytes;
            nl++;
        }
    }
    if (cmd) {
        KlySyncPoint sp = kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 });
        for (uint32_t k = 0; k < ns; k++) r->textures.data[started_slots[k]].pending_sync = sp;
    }
    kly_free(started_slots);
    kly_free(order);
    /* this frame slot's copy of the table (the slot's previous frame has finished) */
    if (r->table.len)
        memcpy(kly_rhi_buffer_map(rhi, r->table_bufs[kly_rhi_frame_slot(rhi)]), r->table.data, sizeof(uint32_t) * r->table.len);
    kly_rg_wait(g, r->stream_wait);
}

void render_stream_need(KlyRenderer *r, const KlyRenderZone *z, float px) {
    if (!r->streaming) return;
    kly_vec_foreach(uint64_t, key, &z->textures) {
        uint64_t at = kly_map_get_or(&r->texture_index, *key, 0);
        if (!at) continue;
        RenderTexture *t = &r->textures.data[at - 1];
        t->need_next = KLY_MAX(t->need_next, px);
    }
}

uint32_t render_stream_table(const KlyRenderer *r) {
    if (!r->streaming || !r->table_bufs[kly_rhi_frame_slot(r->rhi)].id) return KLY_BINDLESS_NONE;
    return kly_rhi_buffer_bindless(r->rhi, r->table_bufs[kly_rhi_frame_slot(r->rhi)]);
}

uint32_t render_stream_bake_table(KlyRenderer *r, const uint64_t *keys, uint32_t count, RenderBakeTextures *out) {
    memset(out, 0, sizeof *out);
    if (!r->streaming) return KLY_BINDLESS_NONE;
    KlyRhi *rhi = r->rhi;
    while (r->table.len < r->textures.len) kly_vec_push(&r->table, KLY_BINDLESS_NONE);
    uint32_t n = KLY_MAX(r->table.len, 1u);
    out->table = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = 4ull * n, .usage = KLY_BUFFER_STORAGE,
                                                               .memory = KLY_MEMORY_UPLOAD, .name = "bake residency" });
    if (!out->table.id) return KLY_BINDLESS_NONE;
    uint32_t *table = kly_rhi_buffer_map(rhi, out->table);
    memset(table, 0xff, 4ull * n); /* KLY_BINDLESS_NONE */
    if (r->table.len) memcpy(table, r->table.data, 4ull * r->table.len);
    KlyCmd *cmd = NULL;
    KlyVec(KlyBuffer) staging = { 0 };
    for (uint32_t k = 0; k < count; k++) {
        uint64_t at = kly_map_get_or(&r->texture_index, keys[k], 0);
        if (!at) continue;
        RenderTexture *t = &r->textures.data[at - 1];
        if (!t->streamed || t->resident == 0) continue; /* whole already (or not streamed) */
        bool listed = false;
        for (uint32_t j = 0; j < k; j++) listed |= keys[j] == keys[k];
        if (listed) continue;
        /* the whole chain, read here like a loader would */
        StreamLoad l = { .source = t->source, .owned = t->owned, .format = t->format, .src_format = t->src_format,
                         .decode = t->decode, .width = t->width, .height = t->height, .skip = t->skip, .first = 0,
                         .count = t->mips };
        memcpy(l.owned_off, t->owned_off, sizeof l.owned_off);
        memcpy(l.owned_size, t->owned_size, sizeof l.owned_size);
        uint64_t total = 0;
        for (uint32_t m = 0; m < l.count; m++) {
            l.dst_off[m] = total;
            l.dst_size[m] = kly_format_mip_bytes(t->format, t->width, t->height, m);
            total = KLY_ALIGN_UP(total + l.dst_size[m], 16ull);
        }
        KlyBuffer buf = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = KLY_MAX(total, 16ull), .memory = KLY_MEMORY_UPLOAD,
                                                                       .name = "bake texture staging" });
        l.dst = buf.id ? kly_rhi_buffer_map(rhi, buf) : NULL;
        if (l.dst) load_run(&l);
        KlyTexture img = { 0 };
        if (l.dst && atomic_load(&l.state) == LOAD_DONE)
            img = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = t->format, .width = t->width, .height = t->height,
                                                                  .mip_levels = t->mips,
                                                                  .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_TRANSFER_DST,
                                                                  .name = "bake texture" });
        if (!img.id) {
            kly_rhi_buffer_destroy(rhi, buf);
            continue;
        }
        if (!cmd) cmd = kly_rhi_cmd_begin(rhi, KLY_QUEUE_GRAPHICS);
        KlyBarrier b = { .texture = img, .after = KLY_RHI_ACCESS_TRANSFER_WRITE, .discard = true };
        kly_cmd_barriers(cmd, &b, 1);
        for (uint32_t m = 0; m < l.count; m++) kly_cmd_copy_buffer_to_texture(cmd, buf, l.dst_off[m], img, m, 0);
        b = (KlyBarrier){ .texture = img, .before = KLY_RHI_ACCESS_TRANSFER_WRITE, .after = KLY_RHI_ACCESS_SHADER_READ };
        kly_cmd_barriers(cmd, &b, 1);
        kly_vec_push(&out->images, img);
        kly_vec_push(&staging, buf);
        table[at - 1] = kly_rhi_texture_bindless(rhi, img);
    }
    if (cmd) kly_rhi_sync_wait(rhi, kly_rhi_submit(rhi, &(KlySubmitDesc){ .cmds = &cmd, .cmd_count = 1 }));
    kly_vec_foreach(KlyBuffer, b, &staging) kly_rhi_buffer_destroy(rhi, *b);
    kly_vec_free(&staging);
    return kly_rhi_buffer_bindless(rhi, out->table);
}

void render_stream_bake_end(KlyRenderer *r, RenderBakeTextures *bt) {
    kly_vec_foreach(KlyTexture, t, &bt->images) kly_rhi_texture_destroy(r->rhi, *t);
    kly_vec_free(&bt->images);
    kly_rhi_buffer_destroy(r->rhi, bt->table);
    memset(bt, 0, sizeof *bt);
}

void render_stream_destroy(KlyRenderer *r) {
    for (uint32_t i = 0; i < KLY_MAX_FRAMES_IN_FLIGHT; i++) kly_rhi_buffer_destroy(r->rhi, r->table_bufs[i]);
    kly_vec_free(&r->table);
}

bool kly_renderer_texture_residency(const KlyRenderer *r, uint64_t guid, KlyTextureResidency *out) {
    uint64_t at = kly_map_get_or(&r->texture_index, guid, 0);
    if (!at) return false;
    const RenderTexture *t = &r->textures.data[at - 1];
    *out = (KlyTextureResidency){ .streamed = t->streamed, .mip_count = t->mips, .resident_mip = t->streamed ? t->resident : 0,
                                  .wanted_mip = t->wanted, .uploading = t->pending.id != 0 || t->load != NULL, .need_px = t->need,
                                  .bytes = t->streamed && t->resident < t->mips ? level_bytes(t, t->resident) : 0 };
    return true;
}

void kly_renderer_texture_memory(const KlyRenderer *r, uint64_t *resident, uint64_t *uploading) {
    uint64_t a = 0, b = 0;
    kly_vec_foreach(const RenderTexture, t, &r->textures) {
        if (!t->streamed) continue;
        if (t->resident < t->mips) a += level_bytes(t, t->resident);
        if (t->pending.id) b += level_bytes(t, t->pending_mip);
    }
    if (resident) *resident = a;
    if (uploading) *uploading = b;
}

void kly_renderer_wait_textures(KlyRenderer *r) {
    if (!r || !r->streaming) return;
    kly_vec_foreach(RenderTexture, t, &r->textures) {
        if (t->load) load_wait(r, t->load);
        if (t->pending.id) kly_rhi_sync_wait(r->rhi, t->pending_sync);
    }
}

void kly_renderer_texture_set_need_floor(KlyRenderer *r, uint64_t key, float px) {
    uint64_t at = kly_map_get_or(&r->texture_index, key, 0);
    if (at) r->textures.data[at - 1].need_floor = px;
}

void kly_renderer_set_texture_budget(KlyRenderer *r, uint64_t bytes) { r->texture_budget = bytes ? bytes : 512ull << 20; }

/* ---- Acquire / release ------------------------------------------------------------------ */

uint32_t kly_renderer_texture_acquire(KlyRenderer *r, uint64_t guid, const KlyRenderTextureDesc *desc) {
    uint64_t at = kly_map_get_or(&r->texture_index, guid, 0);
    if (at) {
        RenderTexture *t = &r->textures.data[at - 1];
        t->refs++;
        if (desc && desc->source && desc->source->release) desc->source->release(desc->source->user);
        return t->bindless;
    }
    RenderTexture rt = { .guid = guid, .refs = 1 };
    if (r->streaming) {
        if (!stream_create(r, &rt, desc)) {
            release_source(&rt);
            return KLY_BINDLESS_NONE;
        }
    } else {
        rt.tex = texture_from(r, desc); /* blocking: the source is not needed afterwards */
        if (desc && desc->source && desc->source->release) desc->source->release(desc->source->user);
        if (!rt.tex.id) return KLY_BINDLESS_NONE;
        rt.bindless = kly_rhi_texture_bindless(r->rhi, rt.tex);
    }
    uint32_t slot;
    if (r->free_textures.len) {
        slot = kly_vec_last(&r->free_textures);
        r->free_textures.len--;
        r->textures.data[slot] = rt;
    } else {
        slot = r->textures.len;
        kly_vec_push(&r->textures, rt);
    }
    if (rt.streamed) {
        r->textures.data[slot].bindless = KLY_TEXTURE_STREAMED | slot;
        while (r->table.len <= slot) kly_vec_push(&r->table, KLY_BINDLESS_NONE);
        r->table.data[slot] = KLY_BINDLESS_NONE;
    }
    kly_map_set(&r->texture_index, guid, slot + 1);
    r->texture_live++;
    return r->textures.data[slot].bindless;
}

void kly_renderer_texture_release(KlyRenderer *r, uint64_t guid) {
    uint64_t at = kly_map_get_or(&r->texture_index, guid, 0);
    if (!at) return;
    RenderTexture *t = &r->textures.data[at - 1];
    if (--t->refs) return;
    /* Last user gone: the GPU copies go once in-flight frames are done. */
    load_drop(r, t); /* the loader is done with its source first */
    kly_rhi_buffer_destroy(r->rhi, t->pending_staging);
    kly_rhi_texture_destroy(r->rhi, t->tex);
    kly_rhi_texture_destroy(r->rhi, t->pending);
    release_source(t);
    if (t->streamed && at - 1 < r->table.len) r->table.data[at - 1] = KLY_BINDLESS_NONE;
    memset(t, 0, sizeof *t);
    kly_map_remove(&r->texture_index, guid);
    kly_vec_push(&r->free_textures, (uint32_t)(at - 1));
    r->texture_live--;
}

uint32_t kly_renderer_texture_find(const KlyRenderer *r, uint64_t guid) {
    uint64_t at = kly_map_get_or(&r->texture_index, guid, 0);
    return at ? r->textures.data[at - 1].bindless : KLY_BINDLESS_NONE;
}

uint32_t kly_renderer_texture_count(const KlyRenderer *r) { return r->texture_live; }

/* ---- colour grading LUTs ---- */

uint32_t kly_renderer_lut_create(KlyRenderer *r, const uint8_t *rgba, uint32_t size) {
    if (!rgba || size < 2 || size > 64) return KLY_BINDLESS_NONE;
    const void *data[1] = { rgba };
    uint64_t bytes[1] = { (uint64_t)size * size * size * 4 };
    KlyTexture t = create_upload(r, KLY_FORMAT_RGBA8_UNORM, size * size, size, 1, data, bytes, "grading lut");
    if (!t.id) return KLY_BINDLESS_NONE;
    kly_vec_push(&r->luts, t);
    return kly_rhi_texture_bindless(r->rhi, t);
}

void kly_renderer_lut_destroy(KlyRenderer *r, uint32_t lut) {
    for (uint32_t i = 0; i < r->luts.len; i++) {
        if (kly_rhi_texture_bindless(r->rhi, r->luts.data[i]) != lut) continue;
        kly_rhi_texture_destroy(r->rhi, r->luts.data[i]); /* deferred past the frames using it */
        kly_vec_swap_remove(&r->luts, i);
        return;
    }
}
