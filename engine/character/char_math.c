/* Deterministic transcendental functions and noise for the character bake.
 *
 * C libraries implement sinf/expf/powf differently, so a bake that used
 * them could differ between Linux and Windows. These are float faces of
 * the core's double series (kly_dsin and the rest, kly/math.h), which use
 * only IEEE basic operations (+, -, *, /, sqrt), floor/frexp/ldexp (exact
 * everywhere) and fixed-order polynomial series in double precision. */
#include "character_internal.h"

#include <math.h>

#define CM_HALF_PI 1.57079632679489661923

float cm_sin(float x) { return (float)kly_dsin(x); }
float cm_cos(float x) { return (float)kly_dsin((double)x + CM_HALF_PI); }

float cm_atan2(float y, float x) { return (float)kly_datan2(y, x); }

float cm_acos(float x) {
    float c = cm_clamp(x, -1.0f, 1.0f);
    return cm_atan2(sqrtf(cm_saturate(1.0f - c * c)), c);
}

float cm_exp(float x) { return (float)kly_dexp(x); }
float cm_log(float x) { return (float)kly_dlog(x); }
float cm_pow(float x, float y) {
    if (x <= 0) return 0.0f;
    return (float)kly_dexp((double)y * kly_dlog(x));
}
float cm_cbrt(float x) {
    if (x == 0) return 0;
    float r = (float)kly_dexp(kly_dlog(fabs((double)x)) / 3.0);
    return x < 0 ? -r : r;
}

KlyQuat cm_quat_axis_angle(KlyVec3 axis, float angle) {
    KlyVec3 a = kly_v3_norm(axis);
    float s = cm_sin(angle * 0.5f);
    return (KlyQuat){ a.x * s, a.y * s, a.z * s, cm_cos(angle * 0.5f) };
}

KlyVec3 cm_rotate(KlyVec3 v, KlyVec3 axis, float angle) {
    return kly_quat_rotate(cm_quat_axis_angle(axis, angle), v);
}

KlyQuat cm_quat_between(KlyVec3 a, KlyVec3 b) {
    float d = kly_v3_dot(a, b);
    if (d < -0.999999f) {
        KlyVec3 p = cm_perp(a);
        return (KlyQuat){ p.x, p.y, p.z, 0.0f };
    }
    KlyVec3 c = kly_v3_cross(a, b);
    return kly_quat_norm((KlyQuat){ c.x, c.y, c.z, 1.0f + d });
}

KlyVec3 cm_perp(KlyVec3 n) {
    KlyVec3 t = fabsf(n.y) < 0.9f ? kly_v3(0, 1, 0) : kly_v3(1, 0, 0);
    return kly_v3_norm(kly_v3_cross(n, t));
}

/* ---- noise ---- */

uint32_t cm_hash_u32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

uint32_t cm_hash3(int32_t x, int32_t y, int32_t z, uint32_t seed) {
    uint32_t h = cm_hash_u32(seed ^ 0x9e3779b9u);
    h = cm_hash_u32(h ^ (uint32_t)x);
    h = cm_hash_u32(h ^ (uint32_t)y * 0x85ebca6bu);
    h = cm_hash_u32(h ^ (uint32_t)z * 0xc2b2ae35u);
    return h;
}

float cm_hash_f(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }

static float grad_dot(uint32_t h, float x, float y, float z) {
    /* 12 edge directions of a cube */
    switch (h % 12u) {
    case 0: return x + y;
    case 1: return -x + y;
    case 2: return x - y;
    case 3: return -x - y;
    case 4: return x + z;
    case 5: return -x + z;
    case 6: return x - z;
    case 7: return -x - z;
    case 8: return y + z;
    case 9: return -y + z;
    case 10: return y - z;
    default: return -y - z;
    }
}

static float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

float cm_noise3(KlyVec3 p, uint32_t seed) {
    float fx = floorf(p.x), fy = floorf(p.y), fz = floorf(p.z);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
    float x = p.x - fx, y = p.y - fy, z = p.z - fz;
    float u = fade(x), v = fade(y), w = fade(z);
    float n[8];
    for (int c = 0; c < 8; ++c) {
        int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
        n[c] = grad_dot(cm_hash3(ix + dx, iy + dy, iz + dz, seed), x - (float)dx, y - (float)dy, z - (float)dz);
    }
    float x00 = cm_lerp(n[0], n[1], u), x10 = cm_lerp(n[2], n[3], u);
    float x01 = cm_lerp(n[4], n[5], u), x11 = cm_lerp(n[6], n[7], u);
    float y0 = cm_lerp(x00, x10, v), y1 = cm_lerp(x01, x11, v);
    return cm_clamp(cm_lerp(y0, y1, w) * 0.9f, -1.0f, 1.0f);
}

float cm_fbm3(KlyVec3 p, uint32_t seed, int octaves) {
    float sum = 0, amp = 0.5f, norm = 0;
    for (int o = 0; o < octaves; ++o) {
        sum += amp * cm_noise3(p, seed + (uint32_t)o * 1013u);
        norm += amp;
        p = kly_v3_scale(p, 2.03f);
        amp *= 0.5f;
    }
    return sum / norm;
}

float cm_cells3(KlyVec3 p, uint32_t seed, uint32_t *out_hash) {
    float fx = floorf(p.x), fy = floorf(p.y), fz = floorf(p.z);
    int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
    float best = 1e9f;
    uint32_t best_h = 0;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                uint32_t h = cm_hash3(ix + dx, iy + dy, iz + dz, seed);
                KlyVec3 f = kly_v3(fx + (float)dx + cm_hash_f(h), fy + (float)dy + cm_hash_f(cm_hash_u32(h + 1)),
                                   fz + (float)dz + cm_hash_f(cm_hash_u32(h + 2)));
                float d = kly_v3_len2(kly_v3_sub(p, f));
                if (d < best) {
                    best = d;
                    best_h = h;
                }
            }
    if (out_hash) *out_hash = best_h;
    return sqrtf(best);
}
