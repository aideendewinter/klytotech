/* Klytotech assets — image importer (stb_image for PNG/JPG/TGA/HDR, own
 * reader for KTX2).
 *
 * Output is RGBA8 (sRGB or linear per the `srgb` setting), RGBA32F for HDR,
 * or the KTX2 payload unchanged. Mips are a 2x2 box filter in integer (or
 * plain float) arithmetic, so cooked bytes never depend on libm. Filtering
 * sRGB data in gamma space is slightly dark on high-contrast edges; that is
 * the price of bit-identical output everywhere. */
#include "assets_internal.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <stb_image.h>

typedef KlyVec(uint8_t) ByteVec;

static bool ext_is(const char *path, const char *ext) {
    KlyStr e = kly_path_extension(kly_str(path));
    if (e.len != strlen(ext)) return false;
    for (size_t i = 0; i < e.len; ++i) {
        char c = e.ptr[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != ext[i]) return false;
    }
    return true;
}

static void halve_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst, uint32_t dw, uint32_t dh) {
    for (uint32_t y = 0; y < dh; ++y) {
        uint32_t y0 = KLY_MIN(y * 2, h - 1), y1 = KLY_MIN(y * 2 + 1, h - 1);
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t x0 = KLY_MIN(x * 2, w - 1), x1 = KLY_MIN(x * 2 + 1, w - 1);
            for (uint32_t c = 0; c < 4; ++c) {
                uint32_t s = src[(y0 * w + x0) * 4 + c] + src[(y0 * w + x1) * 4 + c] +
                             src[(y1 * w + x0) * 4 + c] + src[(y1 * w + x1) * 4 + c];
                dst[(y * dw + x) * 4 + c] = (uint8_t)((s + 2) >> 2);
            }
        }
    }
}

static void halve_rgba32f(const float *src, uint32_t w, uint32_t h, float *dst, uint32_t dw, uint32_t dh) {
    for (uint32_t y = 0; y < dh; ++y) {
        uint32_t y0 = KLY_MIN(y * 2, h - 1), y1 = KLY_MIN(y * 2 + 1, h - 1);
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t x0 = KLY_MIN(x * 2, w - 1), x1 = KLY_MIN(x * 2 + 1, w - 1);
            for (uint32_t c = 0; c < 4; ++c) {
                float s = (src[(y0 * w + x0) * 4 + c] + src[(y0 * w + x1) * 4 + c]) +
                          (src[(y1 * w + x0) * 4 + c] + src[(y1 * w + x1) * 4 + c]);
                dst[(y * dw + x) * 4 + c] = s * 0.25f;
            }
        }
    }
}

static void write_image(const CookInput *in, CookOutput *out, KlyCookedImageInfo info,
                        const KlyCookedMip *mips, const ByteVec *pixels) {
    CookWriter w;
    cw_init(&w, KLY_COOKED_IMAGE, in->guid, in->key);
    cw_section(&w, KLY_FOURCC('I', 'M', 'G', 'I'), 1, &info, sizeof info);
    cw_section(&w, KLY_FOURCC('M', 'I', 'P', 'S'), info.mip_count, mips, sizeof(KlyCookedMip) * info.mip_count);
    cw_section(&w, KLY_FOURCC('P', 'I', 'X', 'L'), pixels->len, pixels->data, pixels->len);
    cw_finish(&w, out);
    cw_free(&w);
}

static bool cook_ktx2(const CookInput *in, CookOutput *out, const uint8_t *data, size_t size) {
    Ktx2Image k;
    const char *err = NULL;
    if (!ktx2_parse(data, size, &k, &err)) {
        COOK_ERROR(out, "image %s: %s", in->source_path, err);
        return false;
    }
    KlyCookedImageInfo info = { k.width, k.height, k.levels, (uint32_t)k.format, KLY_IMAGE_FROM_KTX2, { 0 } };
    KlyCookedMip mips[16];
    ByteVec pixels = { 0 };
    for (uint32_t i = 0; i < k.levels; ++i) {
        mips[i] = (KlyCookedMip){ k.width >> i ? k.width >> i : 1, k.height >> i ? k.height >> i : 1,
                                  pixels.len, k.level[i].size };
        uint32_t at = pixels.len;
        kly_vec_resize(&pixels, at + (uint32_t)k.level[i].size);
        memcpy(pixels.data + at, data + k.level[i].offset, k.level[i].size);
    }
    write_image(in, out, info, mips, &pixels);
    kly_vec_free(&pixels);
    return true;
}

bool cook_image(const CookInput *in, CookOutput *out) {
    size_t size;
    uint8_t *data = (uint8_t *)kly_fs_read(in->source_path, &size);
    if (!data) {
        COOK_ERROR(out, "image: can't read %s", in->source_path);
        return false;
    }
    if (ext_is(in->source_path, "ktx2")) {
        bool ok = cook_ktx2(in, out, data, size);
        kly_free(data);
        return ok;
    }
    if (size > INT32_MAX) {
        kly_free(data);
        COOK_ERROR(out, "image %s: file too large", in->source_path);
        return false;
    }
    bool hdr = stbi_is_hdr_from_memory(data, (int)size) != 0;
    int w = 0, h = 0, comp = 0;
    void *pix = hdr ? (void *)stbi_loadf_from_memory(data, (int)size, &w, &h, &comp, 4)
                    : (void *)stbi_load_from_memory(data, (int)size, &w, &h, &comp, 4);
    kly_free(data);
    if (!pix) {
        COOK_ERROR(out, "image %s: %s", in->source_path, stbi_failure_reason());
        return false;
    }

    bool srgb = setting_bool(in->settings, "srgb", true);
    bool want_mips = setting_bool(in->settings, "mips", true);
    uint32_t bpp = hdr ? 16 : 4;
    KlyCookedImageInfo info = { (uint32_t)w, (uint32_t)h, 1,
                                (uint32_t)(hdr ? KLY_PIXEL_RGBA32_FLOAT
                                               : srgb ? KLY_PIXEL_RGBA8_SRGB : KLY_PIXEL_RGBA8_UNORM),
                                0, { 0 } };
    if (!hdr) {
        const uint8_t *p8 = (const uint8_t *)pix;
        for (size_t i = 3; i < (size_t)w * h * 4; i += 4)
            if (p8[i] != 255) {
                info.flags |= KLY_IMAGE_HAS_ALPHA;
                break;
            }
    }

    KlyCookedMip mips[16];
    ByteVec pixels = { 0 };
    uint32_t mw = (uint32_t)w, mh = (uint32_t)h;
    kly_vec_resize(&pixels, mw * mh * bpp);
    memcpy(pixels.data, pix, (size_t)mw * mh * bpp);
    mips[0] = (KlyCookedMip){ mw, mh, 0, (uint64_t)mw * mh * bpp };
    stbi_image_free(pix);
    while (want_mips && (mw > 1 || mh > 1) && info.mip_count < 16) {
        uint32_t dw = mw > 1 ? mw / 2 : 1, dh = mh > 1 ? mh / 2 : 1;
        const KlyCookedMip *prev = &mips[info.mip_count - 1];
        uint32_t at = pixels.len;
        kly_vec_resize(&pixels, at + dw * dh * bpp);
        const uint8_t *src = pixels.data + prev->offset;
        if (hdr) halve_rgba32f((const float *)(const void *)src, mw, mh, (float *)(void *)(pixels.data + at), dw, dh);
        else halve_rgba8(src, mw, mh, pixels.data + at, dw, dh);
        mips[info.mip_count++] = (KlyCookedMip){ dw, dh, at, (uint64_t)dw * dh * bpp };
        mw = dw;
        mh = dh;
    }
    write_image(in, out, info, mips, &pixels);
    kly_vec_free(&pixels);
    return true;
}
