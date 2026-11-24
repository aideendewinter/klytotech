/* Klytotech editor — snapping and gizmo math (kly/editor_tools.h). */
#include "kly/editor_tools.h"

#include <float.h>

const char *kly_snap_object_name(KlySnapObject m) {
    switch (m) {
    case KLY_SNAP_OBJECT_NONE: return "None";
    case KLY_SNAP_OBJECT_VERTEX: return "Vertex";
    case KLY_SNAP_OBJECT_EDGE: return "Edge";
    case KLY_SNAP_OBJECT_FACE: return "Face";
    case KLY_SNAP_OBJECT_PIVOT: return "Pivot";
    default: return "?";
    }
}

float kly_snap_value(float v, float unit) { return unit > 0 ? roundf(v / unit) * unit : v; }

KlyVec3 kly_snap_grid(KlyVec3 p, float unit) {
    return kly_v3(kly_snap_value(p.x, unit), kly_snap_value(p.y, unit), kly_snap_value(p.z, unit));
}

float kly_snap_angle(float radians, float step_deg) {
    return step_deg > 0 ? kly_snap_value(radians, step_deg * KLY_DEG2RAD) : radians;
}

static KlyVec3 corner(KlyMat4 m, int i) {
    return kly_mat4_mul_point(m, kly_v3((i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f));
}

static KlyVec3 closest_on_segment(KlyVec3 p, KlyVec3 a, KlyVec3 b) {
    KlyVec3 ab = kly_v3_sub(b, a);
    float l2 = kly_v3_len2(ab);
    float t = l2 > 0 ? kly_v3_dot(kly_v3_sub(p, a), ab) / l2 : 0;
    return kly_v3_add(a, kly_v3_scale(ab, KLY_CLAMP(t, 0.0f, 1.0f)));
}

bool kly_snap_object(KlySnapObject mode, KlyVec3 p, const KlyMat4 *targets, uint32_t count, float radius,
                     KlySnapHit *out) {
    static const int edges[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 },
                                      { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
    float best = radius;
    bool found = false;
    for (uint32_t i = 0; i < count; i++) {
        KlyMat4 m = targets[i];
        switch (mode) {
        case KLY_SNAP_OBJECT_VERTEX:
            for (int c = 0; c < 8; c++) {
                KlyVec3 q = corner(m, c);
                float d = kly_v3_dist(p, q);
                if (d <= best) { best = d; found = true; *out = (KlySnapHit){ q, kly_v3(0, 0, 0), i, d }; }
            }
            break;
        case KLY_SNAP_OBJECT_EDGE:
            for (int e = 0; e < 12; e++) {
                KlyVec3 q = closest_on_segment(p, corner(m, edges[e][0]), corner(m, edges[e][1]));
                float d = kly_v3_dist(p, q);
                if (d <= best) { best = d; found = true; *out = (KlySnapHit){ q, kly_v3(0, 0, 0), i, d }; }
            }
            break;
        case KLY_SNAP_OBJECT_FACE: {
            /* In the box's local space: clamp to the box, then push to the
             * nearest face. */
            KlyMat4 inv = kly_mat4_inverse(m);
            KlyVec3 l = kly_mat4_mul_point(inv, p);
            KlyVec3 c = kly_v3(KLY_CLAMP(l.x, -0.5f, 0.5f), KLY_CLAMP(l.y, -0.5f, 0.5f), KLY_CLAMP(l.z, -0.5f, 0.5f));
            float dist[6] = { 0.5f - c.x, c.x + 0.5f, 0.5f - c.y, c.y + 0.5f, 0.5f - c.z, c.z + 0.5f };
            int f = 0;
            for (int k = 1; k < 6; k++)
                if (dist[k] < dist[f]) f = k;
            KlyVec3 n = kly_v3(f == 0 ? 1.0f : f == 1 ? -1.0f : 0.0f, f == 2 ? 1.0f : f == 3 ? -1.0f : 0.0f,
                               f == 4 ? 1.0f : f == 5 ? -1.0f : 0.0f);
            if (f == 0) c.x = 0.5f;
            if (f == 1) c.x = -0.5f;
            if (f == 2) c.y = 0.5f;
            if (f == 3) c.y = -0.5f;
            if (f == 4) c.z = 0.5f;
            if (f == 5) c.z = -0.5f;
            KlyVec3 q = kly_mat4_mul_point(m, c);
            KlyVec3 wn = kly_v3_norm(kly_mat4_mul_dir(kly_mat4_transpose(inv), n));
            float d = kly_v3_dist(p, q);
            if (d <= best) { best = d; found = true; *out = (KlySnapHit){ q, wn, i, d }; }
            break;
        }
        case KLY_SNAP_OBJECT_PIVOT: {
            KlyVec3 q = kly_v3(m.m[12], m.m[13], m.m[14]);
            float d = kly_v3_dist(p, q);
            if (d <= best) { best = d; found = true; *out = (KlySnapHit){ q, kly_v3(0, 0, 0), i, d }; }
            break;
        }
        default: return false;
        }
    }
    return found;
}

KlyQuat kly_snap_align_to_normal(KlyQuat current, KlyVec3 normal) {
    KlyVec3 n = kly_v3_norm(normal);
    if (kly_v3_len2(n) < 1e-8f) return current;
    KlyVec3 up = kly_quat_rotate(current, kly_v3(0, 1, 0));
    KlyVec3 axis = kly_v3_cross(up, n);
    float c = KLY_CLAMP(kly_v3_dot(up, n), -1.0f, 1.0f);
    if (kly_v3_len2(axis) < 1e-10f) {
        if (c > 0) return current;
        /* opposite: half turn around any axis perpendicular to up */
        KlyVec3 any = fabsf(up.x) < 0.9f ? kly_v3(1, 0, 0) : kly_v3(0, 0, 1);
        axis = kly_v3_cross(up, any);
    }
    KlyQuat turn = kly_quat_axis_angle(axis, acosf(c));
    return kly_quat_norm(kly_quat_mul(turn, current));
}

bool kly_ray_aabb(KlyVec3 o, KlyVec3 d, KlyAabb b, float *t) {
    float tmin = 0.0f, tmax = FLT_MAX;
    const float *op = &o.x, *dp = &d.x, *mn = &b.min.x, *mx = &b.max.x;
    for (int i = 0; i < 3; i++) {
        if (fabsf(dp[i]) < 1e-12f) {
            if (op[i] < mn[i] || op[i] > mx[i]) return false;
            continue;
        }
        float inv = 1.0f / dp[i];
        float t0 = (mn[i] - op[i]) * inv, t1 = (mx[i] - op[i]) * inv;
        if (t0 > t1) { float s = t0; t0 = t1; t1 = s; }
        tmin = KLY_MAX(tmin, t0);
        tmax = KLY_MIN(tmax, t1);
        if (tmin > tmax) return false;
    }
    if (t) *t = tmin;
    return true;
}

bool kly_ray_box(KlyVec3 origin, KlyVec3 dir, KlyMat4 box, float *t) {
    KlyMat4 inv = kly_mat4_inverse(box);
    KlyVec3 lo = kly_mat4_mul_point(inv, origin), ld = kly_mat4_mul_dir(inv, dir);
    float lt;
    if (!kly_ray_aabb(lo, ld, (KlyAabb){ kly_v3(-0.5f, -0.5f, -0.5f), kly_v3(0.5f, 0.5f, 0.5f) }, &lt)) return false;
    /* lt is in the box's parameterisation of the same ray: identical t. */
    if (t) *t = lt;
    return true;
}

bool kly_ray_plane(KlyVec3 o, KlyVec3 d, KlyVec3 pp, KlyVec3 pn, float *t) {
    float den = kly_v3_dot(d, pn);
    if (fabsf(den) < 1e-9f) return false;
    float tt = kly_v3_dot(kly_v3_sub(pp, o), pn) / den;
    if (tt < 0) return false;
    if (t) *t = tt;
    return true;
}

bool kly_ray_axis_closest(KlyVec3 o, KlyVec3 d, KlyVec3 ao, KlyVec3 ad, float *s) {
    KlyVec3 u = kly_v3_norm(ad), v = kly_v3_norm(d), w = kly_v3_sub(ao, o);
    float b = kly_v3_dot(u, v), dd = kly_v3_dot(u, w), e = kly_v3_dot(v, w);
    float den = 1.0f - b * b;
    if (fabsf(den) < 1e-6f) return false;
    float sc = (b * e - dd) / den;
    if (s) *s = sc / kly_v3_len(ad);
    return true;
}

float kly_point_segment_distance(KlyVec2 p, KlyVec2 a, KlyVec2 b) {
    float abx = b.x - a.x, aby = b.y - a.y;
    float l2 = abx * abx + aby * aby;
    float t = l2 > 0 ? ((p.x - a.x) * abx + (p.y - a.y) * aby) / l2 : 0;
    t = KLY_CLAMP(t, 0.0f, 1.0f);
    float cx = a.x + abx * t - p.x, cy = a.y + aby * t - p.y;
    return sqrtf(cx * cx + cy * cy);
}
