/* Texture residency keyed by asset GUID (reference counted, see render.h)
 * and the CPU fallback for block-compressed formats the device can't
 * sample: BC1/BC3/BC4/BC5 decode to RGBA8; BC6H/BC7 become a placeholder. */
#include "render_internal.h"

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

uint32_t kly_renderer_texture_acquire(KlyRenderer *r, uint64_t guid, const KlyRenderTextureDesc *desc) {
    uint64_t at = kly_map_get_or(&r->texture_index, guid, 0);
    if (at) {
        RenderTexture *t = &r->textures.data[at - 1];
        t->refs++;
        return t->bindless;
    }
    KlyTexture tex = texture_from(r, desc);
    if (!tex.id) return KLY_BINDLESS_NONE;
    RenderTexture rt = { .guid = guid, .tex = tex, .bindless = kly_rhi_texture_bindless(r->rhi, tex), .refs = 1 };
    uint32_t slot;
    if (r->free_textures.len) {
        slot = kly_vec_last(&r->free_textures);
        r->free_textures.len--;
        r->textures.data[slot] = rt;
    } else {
        slot = r->textures.len;
        kly_vec_push(&r->textures, rt);
    }
    kly_map_set(&r->texture_index, guid, slot + 1);
    r->texture_live++;
    return rt.bindless;
}

void kly_renderer_texture_release(KlyRenderer *r, uint64_t guid) {
    uint64_t at = kly_map_get_or(&r->texture_index, guid, 0);
    if (!at) return;
    RenderTexture *t = &r->textures.data[at - 1];
    if (--t->refs) return;
    /* Last user gone: the GPU copy goes once in-flight frames are done. */
    kly_rhi_texture_destroy(r->rhi, t->tex);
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
