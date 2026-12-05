/* Moon shapes (kly/celestial.h): a body's radius towards each direction
 * from its centre on a longitude x latitude grid, from an ellipsoid with
 * seeded lumps or from a triangle mesh (the farthest crossing of each ray
 * from the centre). The sky shader marches rays against this grid, so a
 * moon of any such shape is lit by the suns pixel by pixel. */
#include "celestial_internal.h"

#include <math.h>
#include <string.h>

#define PI_D 3.14159265358979323846

KlyVec3 kly_celestial_shape_dir(uint32_t x, uint32_t y) {
    double lon = ((double)x + 0.5) / KLY_CELESTIAL_SHAPE_W * 2.0 * PI_D;
    double lat = (((double)y + 0.5) / KLY_CELESTIAL_SHAPE_H - 0.5) * PI_D;
    return kly_v3((float)(sin(lon) * cos(lat)), (float)sin(lat), (float)(cos(lon) * cos(lat)));
}

float kly_celestial_shape_radius(const float *r, KlyVec3 d) {
    float l = sqrtf(kly_v3_len2(d));
    if (!(l > 0)) return r[0];
    double lon = atan2((double)d.x, (double)d.z), lat = asin((double)KLY_CLAMP(d.y / l, -1.0f, 1.0f));
    double fx = lon / (2.0 * PI_D) * KLY_CELESTIAL_SHAPE_W - 0.5, fy = (lat / PI_D + 0.5) * KLY_CELESTIAL_SHAPE_H - 0.5;
    if (fx < 0) fx += KLY_CELESTIAL_SHAPE_W;
    fy = fy < 0 ? 0 : fy > KLY_CELESTIAL_SHAPE_H - 1 ? KLY_CELESTIAL_SHAPE_H - 1 : fy;
    int x0 = (int)floor(fx), y0 = (int)floor(fy);
    float tx = (float)(fx - x0), ty = (float)(fy - y0);
    int x1 = (x0 + 1) % (int)KLY_CELESTIAL_SHAPE_W, y1 = KLY_MIN(y0 + 1, (int)KLY_CELESTIAL_SHAPE_H - 1);
    x0 %= (int)KLY_CELESTIAL_SHAPE_W;
    float a = r[y0 * KLY_CELESTIAL_SHAPE_W + x0], b = r[y0 * KLY_CELESTIAL_SHAPE_W + x1];
    float c = r[y1 * KLY_CELESTIAL_SHAPE_W + x0], e = r[y1 * KLY_CELESTIAL_SHAPE_W + x1];
    return (a + (b - a) * tx) * (1.0f - ty) + (c + (e - c) * tx) * ty;
}

static void normalise(float *r) {
    float mx = 0;
    for (uint32_t i = 0; i < KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H; ++i) mx = r[i] > mx ? r[i] : mx;
    if (mx <= 0) {
        for (uint32_t i = 0; i < KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H; ++i) r[i] = 1.0f;
        return;
    }
    for (uint32_t i = 0; i < KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H; ++i) r[i] /= mx;
}

void kly_celestial_shape_procedural(const KlyCelestialMoon *m, float *r) {
    KlyVec3 ax = m->shape;
    if (!(ax.x > 0) || !(ax.y > 0) || !(ax.z > 0)) ax = kly_v3(1, 1, 1);
    /* seeded lumps: soft bulges and hollows of a few sizes */
    enum { LUMPS = 14 };
    KlyVec3 dirs[LUMPS];
    float amp[LUMPS], width[LUMPS];
    for (uint32_t k = 0; k < LUMPS; ++k) {
        uint64_t h = celestial_hash(m->seed, 0x10f9u, k);
        double z = 2.0 * celestial_unit(h) - 1.0, a = 2.0 * PI_D * celestial_unit(celestial_hash(m->seed, 0x10fau, k));
        double s = sqrt(fmax(0.0, 1.0 - z * z));
        dirs[k] = kly_v3((float)(s * cos(a)), (float)z, (float)(s * sin(a)));
        amp[k] = (float)((celestial_unit(celestial_hash(m->seed, 0x10fbu, k)) - 0.45) * 0.5);
        width[k] = (float)(0.55 + 0.4 * celestial_unit(celestial_hash(m->seed, 0x10fcu, k)));
    }
    for (uint32_t y = 0; y < KLY_CELESTIAL_SHAPE_H; ++y)
        for (uint32_t x = 0; x < KLY_CELESTIAL_SHAPE_W; ++x) {
            KlyVec3 d = kly_celestial_shape_dir(x, y);
            double q = (double)(d.x / ax.x) * (d.x / ax.x) + (double)(d.y / ax.y) * (d.y / ax.y) + (double)(d.z / ax.z) * (d.z / ax.z);
            double rr = 1.0 / sqrt(q);
            double lump = 0;
            for (uint32_t k = 0; k < LUMPS; ++k) {
                double c = (double)kly_v3_dot(d, dirs[k]);
                double t = (c - width[k]) / (1.0 - width[k]);
                if (t > 0) lump += amp[k] * t * t * (3.0 - 2.0 * t);
            }
            r[y * KLY_CELESTIAL_SHAPE_W + x] = (float)(rr * (1.0 + (double)m->lumps * lump));
        }
    normalise(r);
}

/* Möller-Trumbore, both faces: the distance along d, or -1. */
static double ray_tri(KlyVec3 d, KlyVec3 a, KlyVec3 b, KlyVec3 c) {
    KlyVec3 e1 = kly_v3_sub(b, a), e2 = kly_v3_sub(c, a);
    KlyVec3 p = kly_v3_cross(d, e2);
    double det = kly_v3_dot(e1, p);
    if (fabs(det) < 1e-12) return -1;
    double inv = 1.0 / det;
    KlyVec3 t = kly_v3_scale(a, -1.0f); /* origin 0 */
    double u = kly_v3_dot(t, p) * inv;
    if (u < 0 || u > 1) return -1;
    KlyVec3 q = kly_v3_cross(t, e1);
    double v = kly_v3_dot(d, q) * inv;
    if (v < 0 || u + v > 1) return -1;
    double s = kly_v3_dot(e2, q) * inv;
    return s > 0 ? s : -1;
}

void kly_celestial_shape_mesh(const KlyVec3 *verts, uint32_t vert_count, const uint32_t *idx, uint32_t index_count, float *r) {
    const uint32_t N = KLY_CELESTIAL_SHAPE_W * KLY_CELESTIAL_SHAPE_H;
    if (!vert_count || index_count < 3) {
        for (uint32_t i = 0; i < N; ++i) r[i] = 1.0f;
        return;
    }
    KlyVec3 lo = verts[0], hi = verts[0];
    for (uint32_t i = 1; i < vert_count; ++i) {
        lo = kly_v3_min(lo, verts[i]);
        hi = kly_v3_max(hi, verts[i]);
    }
    KlyVec3 mid = kly_v3_scale(kly_v3_add(lo, hi), 0.5f);
    for (uint32_t y = 0; y < KLY_CELESTIAL_SHAPE_H; ++y)
        for (uint32_t x = 0; x < KLY_CELESTIAL_SHAPE_W; ++x) {
            KlyVec3 d = kly_celestial_shape_dir(x, y);
            double far = 0;
            for (uint32_t t = 0; t + 2 < index_count; t += 3) {
                uint32_t i0 = idx[t], i1 = idx[t + 1], i2 = idx[t + 2];
                if (i0 >= vert_count || i1 >= vert_count || i2 >= vert_count) continue;
                double s = ray_tri(d, kly_v3_sub(verts[i0], mid), kly_v3_sub(verts[i1], mid), kly_v3_sub(verts[i2], mid));
                if (s > far) far = s;
            }
            r[y * KLY_CELESTIAL_SHAPE_W + x] = (float)far;
        }
    /* rays that left through a hole take their row's average */
    for (uint32_t y = 0; y < KLY_CELESTIAL_SHAPE_H; ++y) {
        float sum = 0;
        uint32_t n = 0;
        for (uint32_t x = 0; x < KLY_CELESTIAL_SHAPE_W; ++x)
            if (r[y * KLY_CELESTIAL_SHAPE_W + x] > 0) sum += r[y * KLY_CELESTIAL_SHAPE_W + x], ++n;
        for (uint32_t x = 0; x < KLY_CELESTIAL_SHAPE_W; ++x)
            if (!(r[y * KLY_CELESTIAL_SHAPE_W + x] > 0)) r[y * KLY_CELESTIAL_SHAPE_W + x] = n ? sum / (float)n : 0.0f;
    }
    normalise(r);
}
