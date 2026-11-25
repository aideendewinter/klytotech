/* Deterministic transcendental functions and noise for the character bake.
 *
 * C libraries implement sinf/expf/powf differently, so a bake that used
 * them could differ between Linux and Windows. These use only IEEE basic
 * operations (+, -, *, /, sqrt), floor/frexp/ldexp (exact everywhere) and
 * fixed-order polynomial series evaluated in double precision. */
#include "character_internal.h"

#include <math.h>

#define CM_PI 3.14159265358979323846
#define CM_TWO_PI 6.28318530717958647692
#define CM_HALF_PI 1.57079632679489661923
#define CM_LN2 0.69314718055994530942

/* sin of r in [-pi/2, pi/2]: Taylor series to r^17. */
static double sin_poly(double r) {
    double r2 = r * r, term = r, sum = r;
    for (int k = 1; k <= 8; ++k) {
        term *= -r2 / (double)((2 * k) * (2 * k + 1));
        sum += term;
    }
    return sum;
}

static double reduce_pi(double x) {
    double k = floor(x / CM_TWO_PI + 0.5);
    return x - k * CM_TWO_PI; /* [-pi, pi] */
}

static double dsin(double x) {
    double r = reduce_pi(x);
    if (r > CM_HALF_PI) r = CM_PI - r;
    else if (r < -CM_HALF_PI) r = -CM_PI - r;
    return sin_poly(r);
}

float cm_sin(float x) { return (float)dsin(x); }
float cm_cos(float x) { return (float)dsin((double)x + CM_HALF_PI); }

/* atan for |x| <= 1. */
static double atan_unit(double x) {
    bool shifted = false;
    const double t15 = 0.26794919243112270647; /* tan(pi/12) */
    const double sqrt3 = 1.73205080756887729353;
    if (x > t15) {
        x = (x * sqrt3 - 1.0) / (x + sqrt3);
        shifted = true;
    }
    double x2 = x * x, term = x, sum = x;
    for (int k = 1; k <= 9; ++k) {
        term *= -x2;
        sum += term / (double)(2 * k + 1);
    }
    return shifted ? sum + CM_PI / 6.0 : sum;
}

static double datan(double x) {
    double s = x < 0 ? -1.0 : 1.0, a = fabs(x);
    double r = a <= 1.0 ? atan_unit(a) : CM_HALF_PI - atan_unit(1.0 / a);
    return s * r;
}

float cm_atan2(float y, float x) {
    double dy = y, dx = x;
    if (dx == 0.0) return dy > 0 ? (float)CM_HALF_PI : dy < 0 ? (float)-CM_HALF_PI : 0.0f;
    double a = datan(dy / dx);
    if (dx < 0) a += dy >= 0 ? CM_PI : -CM_PI;
    return (float)a;
}

float cm_acos(float x) {
    float c = cm_clamp(x, -1.0f, 1.0f);
    return cm_atan2(sqrtf(cm_saturate(1.0f - c * c)), c);
}

static double dexp(double x) {
    if (x > 700) x = 700;
    if (x < -700) return 0.0;
    double n = floor(x / CM_LN2 + 0.5);
    double f = x - n * CM_LN2; /* |f| <= ln2/2 */
    double term = 1.0, sum = 1.0;
    for (int k = 1; k <= 14; ++k) {
        term *= f / (double)k;
        sum += term;
    }
    return ldexp(sum, (int)n);
}

static double dlog(double x) {
    if (!(x > 0)) return -1e30;
    int e;
    double m = frexp(x, &e); /* [0.5, 1) */
    if (m < 0.70710678118654752440) {
        m *= 2.0;
        e -= 1;
    }
    double s = (m - 1.0) / (m + 1.0), s2 = s * s, term = s, sum = s;
    for (int k = 1; k <= 8; ++k) {
        term *= s2;
        sum += term / (double)(2 * k + 1);
    }
    return 2.0 * sum + (double)e * CM_LN2;
}

float cm_exp(float x) { return (float)dexp(x); }
float cm_log(float x) { return (float)dlog(x); }
float cm_pow(float x, float y) {
    if (x <= 0) return 0.0f;
    return (float)dexp((double)y * dlog(x));
}
float cm_cbrt(float x) {
    if (x == 0) return 0;
    float r = (float)dexp(dlog(fabs((double)x)) / 3.0);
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
