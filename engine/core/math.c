#include "kly/math.h"

KlyQuat kly_quat_slerp(KlyQuat a, KlyQuat b, float t) {
    float d = kly_quat_dot(a, b);
    if (d < 0.0f) {
        b = (KlyQuat){ -b.x, -b.y, -b.z, -b.w };
        d = -d;
    }
    if (d > 0.9995f) {
        KlyQuat r = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                      a.w + (b.w - a.w) * t };
        return kly_quat_norm(r);
    }
    float th = kly_dacosf(d), s = kly_dsinf(th);
    float wa = kly_dsinf((1 - t) * th) / s, wb = kly_dsinf(t * th) / s;
    return (KlyQuat){ a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb,
                      a.w * wa + b.w * wb };
}

static KlyQuat quat_from_basis(KlyVec3 x, KlyVec3 y, KlyVec3 z) {
    float tr = x.x + y.y + z.z;
    KlyQuat q;
    if (tr > 0) {
        float s = sqrtf(tr + 1.0f) * 2;
        q = (KlyQuat){ (y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, 0.25f * s };
    } else if (x.x > y.y && x.x > z.z) {
        float s = sqrtf(1.0f + x.x - y.y - z.z) * 2;
        q = (KlyQuat){ 0.25f * s, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s };
    } else if (y.y > z.z) {
        float s = sqrtf(1.0f + y.y - x.x - z.z) * 2;
        q = (KlyQuat){ (y.x + x.y) / s, 0.25f * s, (z.y + y.z) / s, (z.x - x.z) / s };
    } else {
        float s = sqrtf(1.0f + z.z - x.x - y.y) * 2;
        q = (KlyQuat){ (z.x + x.z) / s, (z.y + y.z) / s, 0.25f * s, (x.y - y.x) / s };
    }
    return kly_quat_norm(q);
}

KlyQuat kly_quat_look_rotation(KlyVec3 forward, KlyVec3 up) {
    KlyVec3 z = kly_v3_norm(kly_v3_neg(forward));
    KlyVec3 x = kly_v3_cross(up, z);
    if (kly_v3_len2(x) < 1e-12f) x = kly_v3_cross(kly_v3(1, 0, 0), z);
    x = kly_v3_norm(x);
    KlyVec3 y = kly_v3_cross(z, x);
    return quat_from_basis(x, y, z);
}

KlyMat4 kly_mat4_mul(KlyMat4 a, KlyMat4 b) {
    KlyMat4 r;
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            float s = 0;
            for (int k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    return r;
}

KlyMat4 kly_mat4_translate(KlyVec3 t) {
    KlyMat4 r = kly_mat4_identity();
    r.m[12] = t.x;
    r.m[13] = t.y;
    r.m[14] = t.z;
    return r;
}

KlyMat4 kly_mat4_scale(KlyVec3 s) {
    KlyMat4 r = kly_mat4_identity();
    r.m[0] = s.x;
    r.m[5] = s.y;
    r.m[10] = s.z;
    return r;
}

KlyMat4 kly_mat4_from_quat(KlyQuat q) {
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    KlyMat4 r = kly_mat4_identity();
    r.m[0] = 1 - 2 * (yy + zz);
    r.m[1] = 2 * (xy + wz);
    r.m[2] = 2 * (xz - wy);
    r.m[4] = 2 * (xy - wz);
    r.m[5] = 1 - 2 * (xx + zz);
    r.m[6] = 2 * (yz + wx);
    r.m[8] = 2 * (xz + wy);
    r.m[9] = 2 * (yz - wx);
    r.m[10] = 1 - 2 * (xx + yy);
    return r;
}

KlyMat4 kly_mat4_trs(KlyVec3 t, KlyQuat q, KlyVec3 s) {
    KlyMat4 r = kly_mat4_from_quat(q);
    for (int i = 0; i < 3; ++i) {
        r.m[0 + i] *= s.x;
        r.m[4 + i] *= s.y;
        r.m[8 + i] *= s.z;
    }
    r.m[12] = t.x;
    r.m[13] = t.y;
    r.m[14] = t.z;
    return r;
}

KlyMat4 kly_mat4_transpose(KlyMat4 m) {
    KlyMat4 r;
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) r.m[c * 4 + row] = m.m[row * 4 + c];
    return r;
}

KlyMat4 kly_mat4_inverse(KlyMat4 mat) {
    const float *m = mat.m;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    KlyMat4 r;
    if (det == 0.0f) return kly_mat4_identity();
    det = 1.0f / det;
    for (int i = 0; i < 16; ++i) r.m[i] = inv[i] * det;
    return r;
}

KlyMat4 kly_mat4_inverse_rigid(KlyMat4 m) {
    KlyMat4 r = kly_mat4_identity();
    for (int c = 0; c < 3; ++c)
        for (int row = 0; row < 3; ++row) r.m[c * 4 + row] = m.m[row * 4 + c];
    KlyVec3 t = kly_v3(m.m[12], m.m[13], m.m[14]);
    r.m[12] = -(r.m[0] * t.x + r.m[4] * t.y + r.m[8] * t.z);
    r.m[13] = -(r.m[1] * t.x + r.m[5] * t.y + r.m[9] * t.z);
    r.m[14] = -(r.m[2] * t.x + r.m[6] * t.y + r.m[10] * t.z);
    return r;
}

KlyMat4 kly_mat4_perspective(float fovy, float aspect, float n, float f) {
    float t = 1.0f / tanf(fovy * 0.5f); // determinism: projection, read by rendering only
    KlyMat4 r = { { 0 } };
    r.m[0] = t / aspect;
    r.m[5] = -t; /* Vulkan clip space has +Y down */
    r.m[10] = f / (n - f);
    r.m[11] = -1.0f;
    r.m[14] = (n * f) / (n - f);
    return r;
}

KlyMat4 kly_mat4_ortho(float l, float r, float b, float t, float n, float f) {
    KlyMat4 m = kly_mat4_identity();
    m.m[0] = 2.0f / (r - l);
    m.m[5] = -2.0f / (t - b);
    m.m[10] = 1.0f / (n - f);
    m.m[12] = -(r + l) / (r - l);
    m.m[13] = (t + b) / (t - b);
    m.m[14] = n / (n - f);
    return m;
}

KlyMat4 kly_mat4_look_at(KlyVec3 eye, KlyVec3 target, KlyVec3 up) {
    KlyVec3 z = kly_v3_norm(kly_v3_sub(eye, target));
    KlyVec3 x = kly_v3_norm(kly_v3_cross(up, z));
    KlyVec3 y = kly_v3_cross(z, x);
    KlyMat4 r = kly_mat4_identity();
    r.m[0] = x.x; r.m[4] = x.y; r.m[8] = x.z;
    r.m[1] = y.x; r.m[5] = y.y; r.m[9] = y.z;
    r.m[2] = z.x; r.m[6] = z.y; r.m[10] = z.z;
    r.m[12] = -kly_v3_dot(x, eye);
    r.m[13] = -kly_v3_dot(y, eye);
    r.m[14] = -kly_v3_dot(z, eye);
    return r;
}

KlyVec4 kly_mat4_mul_v4(KlyMat4 m, KlyVec4 v) {
    return kly_v4(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z + m.m[12] * v.w,
                  m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z + m.m[13] * v.w,
                  m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14] * v.w,
                  m.m[3] * v.x + m.m[7] * v.y + m.m[11] * v.z + m.m[15] * v.w);
}

KlyVec3 kly_mat4_mul_point(KlyMat4 m, KlyVec3 p) {
    KlyVec4 r = kly_mat4_mul_v4(m, kly_v4(p.x, p.y, p.z, 1));
    if (r.w != 0.0f && r.w != 1.0f) return kly_v3(r.x / r.w, r.y / r.w, r.z / r.w);
    return kly_v3(r.x, r.y, r.z);
}

KlyVec3 kly_mat4_mul_dir(KlyMat4 m, KlyVec3 d) {
    KlyVec4 r = kly_mat4_mul_v4(m, kly_v4(d.x, d.y, d.z, 0));
    return kly_v3(r.x, r.y, r.z);
}

bool kly_mat4_near(KlyMat4 a, KlyMat4 b, float eps) {
    for (int i = 0; i < 16; ++i)
        if (fabsf(a.m[i] - b.m[i]) > eps) return false;
    return true;
}

KlyAabb kly_aabb_transform(KlyAabb b, KlyMat4 m) {
    KlyVec3 c = kly_aabb_center(b);
    KlyVec3 e = kly_v3_scale(kly_v3_sub(b.max, b.min), 0.5f);
    KlyVec3 nc = kly_mat4_mul_point(m, c);
    KlyVec3 ne = kly_v3(fabsf(m.m[0]) * e.x + fabsf(m.m[4]) * e.y + fabsf(m.m[8]) * e.z,
                        fabsf(m.m[1]) * e.x + fabsf(m.m[5]) * e.y + fabsf(m.m[9]) * e.z,
                        fabsf(m.m[2]) * e.x + fabsf(m.m[6]) * e.y + fabsf(m.m[10]) * e.z);
    return (KlyAabb){ kly_v3_sub(nc, ne), kly_v3_add(nc, ne) };
}

static KlyPlane plane_norm(float a, float b, float c, float d) {
    float l = sqrtf(a * a + b * b + c * c);
    return (KlyPlane){ kly_v3(a / l, b / l, c / l), d / l };
}

KlyFrustum kly_frustum_from_matrix(KlyMat4 vp) {
    const float *m = vp.m;
#define ROW(i) m[0 + (i)], m[4 + (i)], m[8 + (i)], m[12 + (i)]
    float r0[4] = { ROW(0) }, r1[4] = { ROW(1) }, r2[4] = { ROW(2) }, r3[4] = { ROW(3) };
#undef ROW
    KlyFrustum f;
    f.planes[0] = plane_norm(r3[0] + r0[0], r3[1] + r0[1], r3[2] + r0[2], r3[3] + r0[3]);
    f.planes[1] = plane_norm(r3[0] - r0[0], r3[1] - r0[1], r3[2] - r0[2], r3[3] - r0[3]);
    f.planes[2] = plane_norm(r3[0] + r1[0], r3[1] + r1[1], r3[2] + r1[2], r3[3] + r1[3]);
    f.planes[3] = plane_norm(r3[0] - r1[0], r3[1] - r1[1], r3[2] - r1[2], r3[3] - r1[3]);
    f.planes[4] = plane_norm(r2[0], r2[1], r2[2], r2[3]);                       /* near, z >= 0 */
    f.planes[5] = plane_norm(r3[0] - r2[0], r3[1] - r2[1], r3[2] - r2[2], r3[3] - r2[3]);
    return f;
}

bool kly_frustum_test_aabb(const KlyFrustum *f, KlyAabb b) {
    for (int i = 0; i < 6; ++i) {
        KlyPlane p = f->planes[i];
        KlyVec3 v = kly_v3(p.n.x >= 0 ? b.max.x : b.min.x, p.n.y >= 0 ? b.max.y : b.min.y,
                           p.n.z >= 0 ? b.max.z : b.min.z);
        if (kly_plane_distance(p, v) < 0) return false;
    }
    return true;
}
