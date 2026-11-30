/* Procedural noise and RGBA8 images with mips (see kly/procgen.h). */
#include "procgen_internal.h"

#include <stdlib.h>

/* ---- noise ---- */

uint32_t kly_procgen_hash(int32_t x, int32_t y, int32_t z, uint32_t seed) {
    uint32_t h = seed * 0x9e3779b1u;
    h ^= (uint32_t)x * 0x8da6b343u;
    h ^= (uint32_t)y * 0xd8163841u;
    h ^= (uint32_t)z * 0xcb1ab31fu;
    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    return h ^ (h >> 16);
}

static int32_t wrap_cell(int32_t c, uint32_t period) {
    if (!period) return c;
    int32_t p = (int32_t)period, m = c % p;
    return m < 0 ? m + p : m;
}

static float smooth5(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

float kly_procgen_noise2(float x, float y, uint32_t period, uint32_t seed) {
    float fx = floorf(x), fy = floorf(y);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy;
    float tx = smooth5(x - fx), ty = smooth5(y - fy);
    int32_t x0 = wrap_cell(ix, period), x1 = wrap_cell(ix + 1, period);
    int32_t y0 = wrap_cell(iy, period), y1 = wrap_cell(iy + 1, period);
    float a = kly_procgen_unit(kly_procgen_hash(x0, y0, 0, seed)), b = kly_procgen_unit(kly_procgen_hash(x1, y0, 0, seed));
    float c = kly_procgen_unit(kly_procgen_hash(x0, y1, 0, seed)), d = kly_procgen_unit(kly_procgen_hash(x1, y1, 0, seed));
    float ab = a + (b - a) * tx, cd = c + (d - c) * tx;
    return ab + (cd - ab) * ty;
}

float kly_procgen_fbm2(float x, float y, uint32_t period, uint32_t octaves, uint32_t seed) {
    float sum = 0, amp = 0.5f, norm = 0;
    for (uint32_t o = 0; o < octaves; ++o) {
        sum += amp * kly_procgen_noise2(x, y, period, seed + o * 1013u);
        norm += amp;
        x *= 2.0f, y *= 2.0f, amp *= 0.5f, period *= 2u;
    }
    return norm > 0 ? sum / norm : 0.5f;
}

float kly_procgen_noise3(KlyVec3 p, uint32_t seed) {
    float fx = floorf(p.x), fy = floorf(p.y), fz = floorf(p.z);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
    float tx = smooth5(p.x - fx), ty = smooth5(p.y - fy), tz = smooth5(p.z - fz);
    float v[8];
    for (int k = 0; k < 8; ++k) v[k] = kly_procgen_unit(kly_procgen_hash(ix + (k & 1), iy + ((k >> 1) & 1), iz + (k >> 2), seed));
    float x00 = v[0] + (v[1] - v[0]) * tx, x10 = v[2] + (v[3] - v[2]) * tx;
    float x01 = v[4] + (v[5] - v[4]) * tx, x11 = v[6] + (v[7] - v[6]) * tx;
    float y0 = x00 + (x10 - x00) * ty, y1 = x01 + (x11 - x01) * ty;
    return y0 + (y1 - y0) * tz;
}

float kly_procgen_fbm3(KlyVec3 p, uint32_t octaves, uint32_t seed) {
    float sum = 0, amp = 0.5f, norm = 0;
    for (uint32_t o = 0; o < octaves; ++o) {
        sum += amp * kly_procgen_noise3(p, seed + o * 7919u);
        norm += amp;
        p = kly_v3_scale(p, 2.0f);
        amp *= 0.5f;
    }
    return norm > 0 ? sum / norm : 0.5f;
}

/* ---- images ---- */

void kly_procgen_image_init(KlyProcImage *im, uint32_t width, uint32_t height, bool srgb) {
    memset(im, 0, sizeof *im);
    im->width = width;
    im->height = height;
    im->srgb = srgb;
    im->mip_count = 1;
    im->size = (size_t)width * height * 4;
    im->pixels = KLY_NEW_ARRAY(uint8_t, im->size);
}

void kly_procgen_image_free(KlyProcImage *im) {
    kly_free(im->pixels);
    memset(im, 0, sizeof *im);
}

void kly_procgen_halve_rgba8(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst, uint32_t dw, uint32_t dh) {
    for (uint32_t y = 0; y < dh; ++y)
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t x0 = KLY_MIN(x * 2, w - 1), x1 = KLY_MIN(x * 2 + 1, w - 1);
            uint32_t y0 = KLY_MIN(y * 2, h - 1), y1 = KLY_MIN(y * 2 + 1, h - 1);
            for (int c = 0; c < 4; ++c) {
                uint32_t s = (uint32_t)src[(y0 * w + x0) * 4 + c] + src[(y0 * w + x1) * 4 + c] + src[(y1 * w + x0) * 4 + c] +
                             src[(y1 * w + x1) * 4 + c];
                dst[(y * dw + x) * 4 + c] = (uint8_t)((s + 2) / 4);
            }
        }
}

/* sRGB levels average in linear light (a box filter on encoded bytes
 * darkens the distance). */
static float srgb_to_linear(uint8_t v) {
    float c = (float)v / 255.0f;
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static uint8_t linear_to_srgb(float c) {
    c = KLY_CLAMP(c, 0.0f, 1.0f);
    float s = c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)(s * 255.0f + 0.5f);
}

static void halve_srgb(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst, uint32_t dw, uint32_t dh, const float *lut) {
    for (uint32_t y = 0; y < dh; ++y)
        for (uint32_t x = 0; x < dw; ++x) {
            uint32_t x0 = KLY_MIN(x * 2, w - 1), x1 = KLY_MIN(x * 2 + 1, w - 1);
            uint32_t y0 = KLY_MIN(y * 2, h - 1), y1 = KLY_MIN(y * 2 + 1, h - 1);
            const uint8_t *p[4] = { &src[(y0 * w + x0) * 4], &src[(y0 * w + x1) * 4], &src[(y1 * w + x0) * 4], &src[(y1 * w + x1) * 4] };
            for (int c = 0; c < 3; ++c)
                dst[(y * dw + x) * 4 + c] = linear_to_srgb((lut[p[0][c]] + lut[p[1][c]] + lut[p[2][c]] + lut[p[3][c]]) * 0.25f);
            dst[(y * dw + x) * 4 + 3] = (uint8_t)(((uint32_t)p[0][3] + p[1][3] + p[2][3] + p[3][3] + 2) / 4);
        }
}

static double coverage(const uint8_t *px, size_t n, float cutoff, float scale) {
    size_t in = 0;
    for (size_t i = 0; i < n; ++i) in += (float)px[i * 4 + 3] * scale >= cutoff * 255.0f;
    return (double)in / (double)n;
}

/* Scales a level's alpha so its coverage at the cut-off matches `want`
 * (bisection on the scale: deterministic). */
static void keep_coverage(uint8_t *px, size_t n, float cutoff, double want) {
    float lo = 0.0f, hi = 8.0f;
    for (int it = 0; it < 20; ++it) {
        float mid = 0.5f * (lo + hi);
        if (coverage(px, n, cutoff, mid) < want) lo = mid;
        else hi = mid;
    }
    for (size_t i = 0; i < n; ++i) {
        float a = (float)px[i * 4 + 3] * hi;
        px[i * 4 + 3] = (uint8_t)(a > 255.0f ? 255.0f : a + 0.5f);
    }
}

void kly_procgen_image_mips(KlyProcImage *im, float alpha_cutoff) {
    uint32_t w = im->width, h = im->height, levels = 1;
    size_t total = (size_t)w * h * 4;
    while ((w > 1 || h > 1) && levels < KLY_PROCGEN_MAX_MIPS) {
        w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1;
        total += (size_t)w * h * 4;
        levels++;
    }
    im->pixels = kly_realloc(im->pixels, total);
    im->offset[0] = 0;
    float lut[256];
    for (int i = 0; i < 256; ++i) lut[i] = srgb_to_linear((uint8_t)i);
    double want = alpha_cutoff > 0 ? coverage(im->pixels, (size_t)im->width * im->height, alpha_cutoff, 1.0f) : 0;
    w = im->width, h = im->height;
    size_t at = (size_t)w * h * 4;
    for (uint32_t l = 1; l < levels; ++l) {
        uint32_t dw = w > 1 ? w / 2 : 1, dh = h > 1 ? h / 2 : 1;
        const uint8_t *src = im->pixels + im->offset[l - 1];
        uint8_t *dst = im->pixels + at;
        if (im->srgb) halve_srgb(src, w, h, dst, dw, dh, lut);
        else kly_procgen_halve_rgba8(src, w, h, dst, dw, dh);
        if (alpha_cutoff > 0) keep_coverage(dst, (size_t)dw * dh, alpha_cutoff, want);
        im->offset[l] = at;
        at += (size_t)dw * dh * 4;
        w = dw, h = dh;
    }
    im->mip_count = levels;
    im->size = total;
}

uint64_t kly_procgen_image_hash(const KlyProcImage *im) {
    uint64_t h = kly_hash_combine(kly_hash_u64(im->width), kly_hash_combine(im->height, im->mip_count));
    return kly_hash_combine(h, kly_hash_bytes(im->pixels, im->size, 0));
}
