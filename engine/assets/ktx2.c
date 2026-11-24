/* Klytotech assets — KTX2 container parsing.
 *
 * libktx is large (Basis Universal transcoders, zstd, Vulkan upload code)
 * and we only need to read the container, so this is a small reader for
 * the subset the renderer can consume as-is: 2D, single layer and face,
 * no supercompression, with uncompressed RGBA or BC1-BC7 payloads. Basis
 * and zstd-supercompressed files are rejected with a clear error. */
#include "assets_internal.h"

static const uint8_t ktx2_id[12] = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static KlyPixelFormat from_vk(uint32_t vk) {
    switch (vk) {
    case 37: return KLY_PIXEL_RGBA8_UNORM;    /* VK_FORMAT_R8G8B8A8_UNORM */
    case 43: return KLY_PIXEL_RGBA8_SRGB;     /* VK_FORMAT_R8G8B8A8_SRGB */
    case 97: return KLY_PIXEL_RGBA16_FLOAT;   /* VK_FORMAT_R16G16B16A16_SFLOAT */
    case 109: return KLY_PIXEL_RGBA32_FLOAT;  /* VK_FORMAT_R32G32B32A32_SFLOAT */
    case 131:                                 /* BC1_RGB_UNORM */
    case 133: return KLY_PIXEL_BC1_UNORM;     /* BC1_RGBA_UNORM */
    case 132:
    case 134: return KLY_PIXEL_BC1_SRGB;
    case 137: return KLY_PIXEL_BC3_UNORM;
    case 138: return KLY_PIXEL_BC3_SRGB;
    case 139: return KLY_PIXEL_BC4_UNORM;
    case 141: return KLY_PIXEL_BC5_UNORM;
    case 143: return KLY_PIXEL_BC6H_UFLOAT;
    case 145: return KLY_PIXEL_BC7_UNORM;
    case 146: return KLY_PIXEL_BC7_SRGB;
    default: return KLY_PIXEL_UNKNOWN;
    }
}

static uint64_t level_bytes(KlyPixelFormat f, uint32_t w, uint32_t h) {
    uint32_t b = kly_pixel_format_block_bytes(f);
    if (kly_pixel_format_is_compressed(f)) return (uint64_t)((w + 3) / 4) * ((h + 3) / 4) * b;
    return (uint64_t)w * h * b;
}

#define FAIL(msg) return (*err = (msg), false)

bool ktx2_parse(const uint8_t *data, size_t size, Ktx2Image *out, const char **err) {
    memset(out, 0, sizeof *out);
    if (size < 80 || memcmp(data, ktx2_id, sizeof ktx2_id) != 0) FAIL("not a KTX2 file");
    uint32_t vk = rd32(data + 12);
    uint32_t w = rd32(data + 20), h = rd32(data + 24), depth = rd32(data + 28);
    uint32_t layers = rd32(data + 32), faces = rd32(data + 36), levels = rd32(data + 40);
    uint32_t super = rd32(data + 44);
    if (super != 0) FAIL("KTX2 supercompression (Basis/zstd) is not supported");
    if (vk == 0) FAIL("KTX2 with VK_FORMAT_UNDEFINED (Basis) is not supported");
    out->format = from_vk(vk);
    if (out->format == KLY_PIXEL_UNKNOWN) FAIL("unsupported KTX2 vkFormat");
    if (depth > 1 || layers > 1 || faces != 1) FAIL("only 2D single-layer KTX2 textures are supported");
    if (!w || !h || w > 32768 || h > 32768) FAIL("bad KTX2 dimensions");
    if (levels == 0) levels = 1;
    if (levels > 16) FAIL("too many KTX2 mip levels");
    if (80 + (uint64_t)levels * 24 > size) FAIL("truncated KTX2 level index");
    out->width = w;
    out->height = h;
    out->levels = levels;
    for (uint32_t i = 0; i < levels; ++i) {
        const uint8_t *e = data + 80 + i * 24;
        uint64_t off = rd64(e), len = rd64(e + 8);
        uint32_t lw = w >> i ? w >> i : 1, lh = h >> i ? h >> i : 1;
        if (off > size || len > size - off) FAIL("KTX2 level outside the file");
        if (len != level_bytes(out->format, lw, lh)) FAIL("KTX2 level has the wrong size");
        out->level[i].offset = off;
        out->level[i].size = len;
    }
    return true;
}
