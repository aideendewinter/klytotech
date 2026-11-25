/* Splines for path animation, follow-path constraints and camera tracks:
 * evaluated by arc length through a fixed sampling table, with an up
 * vector parallel-transported along the curve (see anim_pose.h). */
#include "anim_internal.h"

#include <math.h>

#define SPLINE_STEPS 24u

struct KlySpline {
    uint32_t type;
    bool closed;
    KlyVec3 *points;
    uint32_t point_count;
    float *tilt;           /* per anchor */
    uint32_t segments;
    /* table: segments * SPLINE_STEPS + 1 samples */
    float *lengths;        /* cumulative arc length */
    KlyVec3 *ups;          /* transported up per sample */
    uint32_t samples;
    float total;
};

static uint32_t anchor_count(const KlySpline *s) {
    return s->type == KLY_SPLINE_BEZIER ? (s->point_count + 2) / 3 : s->point_count;
}

static KlyVec3 anchor(const KlySpline *s, int64_t i) {
    uint32_t n = anchor_count(s);
    if (s->closed) i = ((i % (int64_t)n) + (int64_t)n) % (int64_t)n;
    else i = i < 0 ? 0 : i >= (int64_t)n ? (int64_t)n - 1 : i;
    return s->points[s->type == KLY_SPLINE_BEZIER ? (uint32_t)i * 3 : (uint32_t)i];
}

/* Position and derivative on segment seg at local parameter t in [0, 1]. */
static void seg_eval(const KlySpline *s, uint32_t seg, float t, KlyVec3 *p, KlyVec3 *d) {
    if (s->type == KLY_SPLINE_POLYLINE) {
        KlyVec3 a = anchor(s, seg), b = anchor(s, (int64_t)seg + 1);
        *p = kly_v3_lerp(a, b, t);
        *d = kly_v3_sub(b, a);
        return;
    }
    KlyVec3 p0, p1, p2, p3;
    if (s->type == KLY_SPLINE_BEZIER) {
        uint32_t n = anchor_count(s);
        uint32_t a = seg, b = (seg + 1) % n;
        p0 = s->points[a * 3];
        p1 = a * 3 + 1 < s->point_count ? s->points[a * 3 + 1] : p0;
        p3 = s->points[b * 3];
        p2 = a * 3 + 2 < s->point_count ? s->points[a * 3 + 2] : p3;
    } else { /* uniform Catmull-Rom -> bezier */
        KlyVec3 a = anchor(s, (int64_t)seg - 1), b = anchor(s, seg), c = anchor(s, (int64_t)seg + 1),
                e = anchor(s, (int64_t)seg + 2);
        p0 = b;
        p3 = c;
        p1 = kly_v3_add(b, kly_v3_scale(kly_v3_sub(c, a), 1.0f / 6.0f));
        p2 = kly_v3_sub(c, kly_v3_scale(kly_v3_sub(e, b), 1.0f / 6.0f));
    }
    float it = 1.0f - t;
    *p = kly_v3_add(kly_v3_add(kly_v3_scale(p0, it * it * it), kly_v3_scale(p1, 3 * it * it * t)),
                    kly_v3_add(kly_v3_scale(p2, 3 * it * t * t), kly_v3_scale(p3, t * t * t)));
    *d = kly_v3_add(kly_v3_add(kly_v3_scale(kly_v3_sub(p1, p0), 3 * it * it), kly_v3_scale(kly_v3_sub(p2, p1), 6 * it * t)),
                    kly_v3_scale(kly_v3_sub(p3, p2), 3 * t * t));
}

KlySpline *kly_spline_create(const KlySplineDesc *desc) {
    uint32_t n = desc->point_count;
    if (!desc->points || n < 2 || desc->type > KLY_SPLINE_BEZIER || (desc->type == KLY_SPLINE_BEZIER && n < 4)) {
        kly_log_error("anim: spline needs at least 2 points (4 for bezier)");
        return NULL;
    }
    KlySpline *s = KLY_NEW(KlySpline);
    s->type = desc->type;
    s->closed = desc->closed;
    s->point_count = n;
    s->points = KLY_NEW_ARRAY(KlyVec3, n);
    memcpy(s->points, desc->points, sizeof(KlyVec3) * n);
    uint32_t an = anchor_count(s);
    s->tilt = KLY_NEW_ARRAY(float, an);
    if (desc->tilt) memcpy(s->tilt, desc->tilt, sizeof(float) * an);
    s->segments = s->closed ? an : an - 1;
    s->samples = s->segments * SPLINE_STEPS + 1;
    s->lengths = KLY_NEW_ARRAY(float, s->samples);
    s->ups = KLY_NEW_ARRAY(KlyVec3, s->samples);
    KlyVec3 prev_p = kly_v3(0, 0, 0), prev_t = kly_v3(0, 0, 0), up = kly_v3(0, 1, 0);
    double len = 0;
    for (uint32_t i = 0; i < s->samples; i++) {
        uint32_t seg = i / SPLINE_STEPS;
        float t = (float)(i % SPLINE_STEPS) / SPLINE_STEPS;
        if (seg == s->segments) seg = s->segments - 1, t = 1.0f;
        KlyVec3 p, d;
        seg_eval(s, seg, t, &p, &d);
        KlyVec3 tan = kly_v3_norm(d);
        if (i) {
            len += kly_v3_dist(p, prev_p);
            /* transport: rotate up by the rotation taking prev_t onto tan */
            if (kly_v3_len2(prev_t) > 0 && kly_v3_len2(tan) > 0) up = kly_quat_rotate(kly_quat_from_to(prev_t, tan), up);
        } else if (kly_v3_len2(tan) > 0) {
            if (fabsf(kly_v3_dot(tan, up)) > 0.999f) up = kly_v3(0, 0, -1);
        }
        if (kly_v3_len2(tan) > 0) up = kly_v3_norm(kly_v3_sub(up, kly_v3_scale(tan, kly_v3_dot(up, tan))));
        s->lengths[i] = (float)len;
        s->ups[i] = up;
        prev_p = p;
        if (kly_v3_len2(tan) > 0) prev_t = tan;
    }
    s->total = (float)len;
    return s;
}

void kly_spline_destroy(KlySpline *s) {
    if (!s) return;
    kly_free(s->points);
    kly_free(s->tilt);
    kly_free(s->lengths);
    kly_free(s->ups);
    kly_free(s);
}

float kly_spline_length(const KlySpline *s) { return s->total; }

void kly_spline_eval(const KlySpline *s, float u, KlyVec3 *pos, KlyVec3 *tangent, KlyVec3 *up) {
    if (s->closed) u -= floorf(u);
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    float target = u * s->total;
    uint32_t lo = 0, hi = s->samples - 1;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (s->lengths[mid] <= target) lo = mid;
        else hi = mid;
    }
    float span = s->lengths[hi] - s->lengths[lo];
    float a = span > 0 ? (target - s->lengths[lo]) / span : 0.0f;
    float g = ((float)lo + a) / SPLINE_STEPS; /* global segment parameter */
    uint32_t seg = (uint32_t)g;
    if (seg >= s->segments) seg = s->segments - 1;
    float t = g - (float)seg;
    KlyVec3 p, d;
    seg_eval(s, seg, t > 1 ? 1 : t, &p, &d);
    KlyVec3 tan = kly_v3_norm(d);
    if (pos) *pos = p;
    if (tangent) *tangent = tan;
    if (up) {
        KlyVec3 uv = kly_v3_norm(kly_v3_lerp(s->ups[lo], s->ups[hi], a));
        uv = kly_v3_norm(kly_v3_sub(uv, kly_v3_scale(tan, kly_v3_dot(uv, tan))));
        uint32_t an = anchor_count(s);
        float tilt = s->tilt[seg % an] + (s->tilt[(seg + 1) % an] - s->tilt[seg % an]) * t;
        if (tilt != 0.0f) uv = kly_quat_rotate(kly_quat_axis_angle(tan, tilt), uv);
        *up = uv;
    }
}
