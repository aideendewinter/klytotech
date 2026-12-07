/* Klytotech — vector math. Right-handed, Y up, column-major matrices,
 * column vectors (p' = M * p). Depth range [0, 1] (Vulkan). */
#ifndef KLY_MATH_H
#define KLY_MATH_H

#include "base.h"

#include <math.h>

KLY_EXTERN_C_BEGIN

#define KLY_PI 3.14159265358979323846f
#define KLY_DEG2RAD (KLY_PI / 180.0f)

typedef struct KlyVec2 { float x, y; } KlyVec2;
typedef struct KlyVec3 { float x, y, z; } KlyVec3;
typedef struct KlyVec4 { float x, y, z, w; } KlyVec4;
typedef struct KlyQuat { float x, y, z, w; } KlyQuat;
typedef struct KlyMat4 { float m[16]; } KlyMat4;   /* m[col*4 + row] */
typedef struct KlyDVec3 { double x, y, z; } KlyDVec3;
typedef struct KlyIVec3 { int32_t x, y, z; } KlyIVec3;
typedef struct KlyAabb { KlyVec3 min, max; } KlyAabb;
typedef struct KlyPlane { KlyVec3 n; float d; } KlyPlane; /* dot(n, p) + d = 0 */
typedef struct KlyTransform { KlyVec3 pos; KlyQuat rot; KlyVec3 scale; } KlyTransform;

static inline KlyVec2 kly_v2(float x, float y) { return (KlyVec2){ x, y }; }
static inline KlyVec3 kly_v3(float x, float y, float z) { return (KlyVec3){ x, y, z }; }
static inline KlyVec4 kly_v4(float x, float y, float z, float w) { return (KlyVec4){ x, y, z, w }; }
static inline KlyIVec3 kly_iv3(int32_t x, int32_t y, int32_t z) { return (KlyIVec3){ x, y, z }; }

static inline KlyVec3 kly_v3_add(KlyVec3 a, KlyVec3 b) { return kly_v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline KlyVec3 kly_v3_sub(KlyVec3 a, KlyVec3 b) { return kly_v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline KlyVec3 kly_v3_mul(KlyVec3 a, KlyVec3 b) { return kly_v3(a.x * b.x, a.y * b.y, a.z * b.z); }
static inline KlyVec3 kly_v3_scale(KlyVec3 a, float s) { return kly_v3(a.x * s, a.y * s, a.z * s); }
static inline KlyVec3 kly_v3_neg(KlyVec3 a) { return kly_v3(-a.x, -a.y, -a.z); }
static inline float kly_v3_dot(KlyVec3 a, KlyVec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline KlyVec3 kly_v3_cross(KlyVec3 a, KlyVec3 b) {
    return kly_v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline float kly_v3_len2(KlyVec3 a) { return kly_v3_dot(a, a); }
static inline float kly_v3_len(KlyVec3 a) { return sqrtf(kly_v3_dot(a, a)); }
static inline KlyVec3 kly_v3_norm(KlyVec3 a) {
    float l = kly_v3_len(a);
    return l > 0.0f ? kly_v3_scale(a, 1.0f / l) : kly_v3(0, 0, 0);
}
static inline KlyVec3 kly_v3_lerp(KlyVec3 a, KlyVec3 b, float t) {
    return kly_v3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}
static inline KlyVec3 kly_v3_min(KlyVec3 a, KlyVec3 b) { return kly_v3(fminf(a.x, b.x), fminf(a.y, b.y), fminf(a.z, b.z)); }
static inline KlyVec3 kly_v3_max(KlyVec3 a, KlyVec3 b) { return kly_v3(fmaxf(a.x, b.x), fmaxf(a.y, b.y), fmaxf(a.z, b.z)); }
static inline float kly_v3_dist(KlyVec3 a, KlyVec3 b) { return kly_v3_len(kly_v3_sub(a, b)); }
static inline bool kly_v3_near(KlyVec3 a, KlyVec3 b, float eps) {
    return fabsf(a.x - b.x) <= eps && fabsf(a.y - b.y) <= eps && fabsf(a.z - b.z) <= eps;
}

static inline KlyDVec3 kly_dv3(double x, double y, double z) { return (KlyDVec3){ x, y, z }; }
static inline KlyDVec3 kly_dv3_add(KlyDVec3 a, KlyDVec3 b) { return kly_dv3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline KlyDVec3 kly_dv3_sub(KlyDVec3 a, KlyDVec3 b) { return kly_dv3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline KlyVec3 kly_dv3_to_v3(KlyDVec3 a) { return kly_v3((float)a.x, (float)a.y, (float)a.z); }
static inline KlyDVec3 kly_v3_to_dv3(KlyVec3 a) { return kly_dv3(a.x, a.y, a.z); }

static inline bool kly_iv3_eq(KlyIVec3 a, KlyIVec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
static inline KlyIVec3 kly_iv3_add(KlyIVec3 a, KlyIVec3 b) { return kly_iv3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline KlyIVec3 kly_iv3_sub(KlyIVec3 a, KlyIVec3 b) { return kly_iv3(a.x - b.x, a.y - b.y, a.z - b.z); }

/* ---- Quaternions ---- */

static inline KlyQuat kly_quat_identity(void) { return (KlyQuat){ 0, 0, 0, 1 }; }
static inline KlyQuat kly_quat_axis_angle(KlyVec3 axis, float rad) {
    KlyVec3 a = kly_v3_norm(axis);
    float s = sinf(rad * 0.5f);
    return (KlyQuat){ a.x * s, a.y * s, a.z * s, cosf(rad * 0.5f) };
}
static inline KlyQuat kly_quat_mul(KlyQuat a, KlyQuat b) {
    return (KlyQuat){
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}
static inline KlyQuat kly_quat_conj(KlyQuat q) { return (KlyQuat){ -q.x, -q.y, -q.z, q.w }; }
static inline KlyQuat kly_quat_norm(KlyQuat q) {
    float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return l > 0 ? (KlyQuat){ q.x / l, q.y / l, q.z / l, q.w / l } : kly_quat_identity();
}
static inline KlyVec3 kly_quat_rotate(KlyQuat q, KlyVec3 v) {
    KlyVec3 u = kly_v3(q.x, q.y, q.z);
    KlyVec3 t = kly_v3_scale(kly_v3_cross(u, v), 2.0f);
    return kly_v3_add(kly_v3_add(v, kly_v3_scale(t, q.w)), kly_v3_cross(u, t));
}
static inline float kly_quat_dot(KlyQuat a, KlyQuat b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
KlyQuat kly_quat_slerp(KlyQuat a, KlyQuat b, float t);
/* Rotation whose -Z axis points along forward, with the given up hint. */
KlyQuat kly_quat_look_rotation(KlyVec3 forward, KlyVec3 up);

/* ---- Matrices ---- */

static inline KlyMat4 kly_mat4_identity(void) {
    KlyMat4 r = { { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } };
    return r;
}
KlyMat4 kly_mat4_mul(KlyMat4 a, KlyMat4 b);
KlyMat4 kly_mat4_translate(KlyVec3 t);
KlyMat4 kly_mat4_scale(KlyVec3 s);
KlyMat4 kly_mat4_from_quat(KlyQuat q);
KlyMat4 kly_mat4_trs(KlyVec3 t, KlyQuat r, KlyVec3 s);
KlyMat4 kly_mat4_inverse(KlyMat4 m);
/* Inverse of a rigid transform (rotation + translation only). */
KlyMat4 kly_mat4_inverse_rigid(KlyMat4 m);
KlyMat4 kly_mat4_transpose(KlyMat4 m);
/* Right-handed, depth [0,1], Y flipped for Vulkan clip space. */
KlyMat4 kly_mat4_perspective(float fovy_rad, float aspect, float znear, float zfar);
KlyMat4 kly_mat4_ortho(float l, float r, float b, float t, float n, float f);
KlyMat4 kly_mat4_look_at(KlyVec3 eye, KlyVec3 target, KlyVec3 up);
KlyVec3 kly_mat4_mul_point(KlyMat4 m, KlyVec3 p);
KlyVec3 kly_mat4_mul_dir(KlyMat4 m, KlyVec3 d);
KlyVec4 kly_mat4_mul_v4(KlyMat4 m, KlyVec4 v);
bool kly_mat4_near(KlyMat4 a, KlyMat4 b, float eps);

/* ---- Transforms ---- */

static inline KlyTransform kly_transform_identity(void) {
    return (KlyTransform){ kly_v3(0, 0, 0), kly_quat_identity(), kly_v3(1, 1, 1) };
}
static inline KlyMat4 kly_transform_matrix(KlyTransform t) { return kly_mat4_trs(t.pos, t.rot, t.scale); }

/* ---- Bounds and planes ---- */

static inline KlyAabb kly_aabb_empty(void) {
    return (KlyAabb){ kly_v3(INFINITY, INFINITY, INFINITY), kly_v3(-INFINITY, -INFINITY, -INFINITY) };
}
static inline void kly_aabb_expand(KlyAabb *b, KlyVec3 p) {
    b->min = kly_v3_min(b->min, p);
    b->max = kly_v3_max(b->max, p);
}
static inline bool kly_aabb_contains(KlyAabb outer, KlyAabb inner) {
    return inner.min.x >= outer.min.x && inner.min.y >= outer.min.y && inner.min.z >= outer.min.z &&
           inner.max.x <= outer.max.x && inner.max.y <= outer.max.y && inner.max.z <= outer.max.z;
}
static inline bool kly_aabb_overlaps(KlyAabb a, KlyAabb b) {
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y &&
           a.min.z <= b.max.z && a.max.z >= b.min.z;
}
static inline KlyVec3 kly_aabb_center(KlyAabb b) { return kly_v3_scale(kly_v3_add(b.min, b.max), 0.5f); }
KlyAabb kly_aabb_transform(KlyAabb b, KlyMat4 m);

static inline KlyPlane kly_plane_from_point_normal(KlyVec3 p, KlyVec3 n) {
    KlyVec3 nn = kly_v3_norm(n);
    return (KlyPlane){ nn, -kly_v3_dot(nn, p) };
}
static inline float kly_plane_distance(KlyPlane pl, KlyVec3 p) { return kly_v3_dot(pl.n, p) + pl.d; }

/* Frustum planes (inward-facing normals) extracted from a view-projection. */
typedef struct KlyFrustum { KlyPlane planes[6]; } KlyFrustum;
KlyFrustum kly_frustum_from_matrix(KlyMat4 view_proj);
bool kly_frustum_test_aabb(const KlyFrustum *f, KlyAabb b);

/* ---- Deterministic transcendentals ----
 * libm's sin/cos/pow/... round differently between C libraries (glibc,
 * mingw, the MSVC CRT), so anything a simulation, a save or a compared
 * hash reads uses these instead: the same bits on every platform. They
 * use only IEEE basic operations, floor/frexp/ldexp and fixed-order
 * series in double. Accuracy: sin/cos about 1e-15 absolute for |x| up to
 * a few thousand (the reduction to [-pi, pi] loses about |x| * 2e-16);
 * atan, exp and log a few ulp of double; pow as exp(y log x). */
double kly_dsin(double x);
double kly_dcos(double x);
double kly_dtan(double x);             /* sin / cos */
double kly_datan(double x);
double kly_datan2(double y, double x); /* (0, 0): 0 */
double kly_dacos(double x);            /* x clamped to [-1, 1] */
double kly_dasin(double x);            /* x clamped to [-1, 1] */
double kly_dexp(double x);             /* x clamped to 700 above; 0 below -700 */
double kly_dlog(double x);             /* x <= 0: -1e30 */
/* x^y as exp(y log |x|): y = 0 gives 1; x = 0 gives 0 (y > 0) or
 * infinity; x < 0 needs a whole y (its sign from y's parity), else NaN. */
double kly_dpow(double x, double y);
/* Their float faces (computed in double, rounded once). */
static inline float kly_dsinf(float x) { return (float)kly_dsin(x); }
static inline float kly_dcosf(float x) { return (float)kly_dcos(x); }
static inline float kly_dtanf(float x) { return (float)kly_dtan(x); }
static inline float kly_datanf(float x) { return (float)kly_datan(x); }
static inline float kly_datan2f(float y, float x) { return (float)kly_datan2(y, x); }
static inline float kly_dacosf(float x) { return (float)kly_dacos(x); }
static inline float kly_dasinf(float x) { return (float)kly_dasin(x); }
static inline float kly_dexpf(float x) { return (float)kly_dexp(x); }
static inline float kly_dpowf(float x, float y) { return (float)kly_dpow(x, y); }
/* sqrt(x^2 + y^2), exact squares in double: no overflow in float range. */
static inline float kly_dhypotf(float x, float y) { return (float)sqrt((double)x * x + (double)y * y); }

KLY_EXTERN_C_END

#endif
