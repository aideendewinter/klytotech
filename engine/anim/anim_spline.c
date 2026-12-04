/* Splines for path animation, follow-path constraints and camera tracks:
 * evaluated by arc length through a fixed sampling table, with an up
 * vector parallel-transported along the curve (see anim_pose.h). */
#include "anim_internal.h"
#include "kly/fs.h"

#include <math.h>
#include <stdlib.h>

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

/* ---- editable spline data and .kspline files ---- */

static const char *const type_names[3] = { "polyline", "catmull_rom", "bezier" };
static const char *const handle_names[KLY_SPLINE_HANDLE_COUNT] = { "auto", "aligned", "free" };

void kly_spline_data_init(KlySplineData *s, uint32_t type) {
    memset(s, 0, sizeof *s);
    s->type = type <= KLY_SPLINE_BEZIER ? type : KLY_SPLINE_CATMULL_ROM;
}

void kly_spline_data_free(KlySplineData *s) {
    kly_vec_free(&s->points);
    memset(s, 0, sizeof *s);
}

void kly_spline_data_copy(KlySplineData *dst, const KlySplineData *src) {
    *dst = *src;
    memset(&dst->points, 0, sizeof dst->points);
    kly_vec_reserve(&dst->points, src->points.len);
    for (uint32_t i = 0; i < src->points.len; i++) kly_vec_push(&dst->points, src->points.data[i]);
}

bool kly_spline_data_equal(const KlySplineData *a, const KlySplineData *b) {
    if (a->guid != b->guid || a->type != b->type || a->closed != b->closed || a->points.len != b->points.len) return false;
    return a->points.len == 0 || memcmp(a->points.data, b->points.data, sizeof(KlySplinePoint) * a->points.len) == 0;
}

/* The curve's control points (KlySplineDesc layout) and per-anchor tilt. */
static uint32_t desc_points(const KlySplineData *s, KlyVec3 **pts_out, float **tilt_out) {
    uint32_t n = s->points.len;
    const KlySplinePoint *p = s->points.data;
    uint32_t count = s->type != KLY_SPLINE_BEZIER ? n : n == 0 ? 0 : s->closed ? 3 * n : 3 * (n - 1) + 1;
    KlyVec3 *pts = count ? KLY_NEW_ARRAY(KlyVec3, count) : NULL;
    float *tilt = n ? KLY_NEW_ARRAY(float, n) : NULL;
    for (uint32_t i = 0; i < n; i++) {
        tilt[i] = p[i].tilt;
        if (s->type != KLY_SPLINE_BEZIER) {
            pts[i] = p[i].pos;
            continue;
        }
        pts[3 * i] = p[i].pos;
        if (3 * i + 2 < count) {
            const KlySplinePoint *nx = &p[(i + 1) % n];
            pts[3 * i + 1] = kly_v3_add(p[i].pos, p[i].out);
            pts[3 * i + 2] = kly_v3_add(nx->pos, nx->in);
        }
    }
    *pts_out = pts;
    *tilt_out = tilt;
    return count;
}

KlySpline *kly_spline_data_build(const KlySplineData *s) {
    if (s->points.len < 2) return NULL;
    KlyVec3 *pts;
    float *tilt;
    uint32_t count = desc_points(s, &pts, &tilt);
    KlySpline *sp = kly_spline_create(&(KlySplineDesc){ .type = s->type, .points = pts, .point_count = count,
                                                        .closed = s->closed, .tilt = tilt });
    kly_free(pts);
    kly_free(tilt);
    return sp;
}

uint32_t kly_spline_data_segments(const KlySplineData *s) {
    uint32_t n = s->points.len;
    return n < 2 ? 0 : s->closed ? n : n - 1;
}

KlyVec3 kly_spline_data_eval_segment(const KlySplineData *s, uint32_t segment, float t) {
    uint32_t segs = kly_spline_data_segments(s);
    if (!segs) return s->points.len ? s->points.data[0].pos : kly_v3(0, 0, 0);
    KlyVec3 *pts;
    float *tilt;
    uint32_t count = desc_points(s, &pts, &tilt);
    KlySpline tmp = { .type = s->type, .closed = s->closed, .points = pts, .point_count = count };
    KlyVec3 p, d;
    seg_eval(&tmp, segment < segs ? segment : segs - 1, t < 0 ? 0 : t > 1 ? 1 : t, &p, &d);
    kly_free(pts);
    kly_free(tilt);
    return p;
}

void kly_spline_data_update(KlySplineData *s) {
    uint32_t n = s->points.len;
    KlySplinePoint *p = s->points.data;
    for (uint32_t i = 0; i < n; i++) {
        if (p[i].handle == KLY_SPLINE_HANDLE_AUTO) {
            bool has_prev = i > 0 || s->closed, has_next = i + 1 < n || s->closed;
            KlyVec3 prev = has_prev ? p[(i + n - 1) % n].pos : p[i].pos, next = has_next ? p[(i + 1) % n].pos : p[i].pos;
            if (n < 2) {
                p[i].in = p[i].out = kly_v3(0, 0, 0);
                continue;
            }
            KlyVec3 dir = kly_v3_norm(kly_v3_sub(next, prev));
            p[i].out = has_next ? kly_v3_scale(dir, kly_v3_dist(next, p[i].pos) / 3.0f) : kly_v3(0, 0, 0);
            p[i].in = has_prev ? kly_v3_scale(dir, -kly_v3_dist(prev, p[i].pos) / 3.0f) : kly_v3(0, 0, 0);
            if (!has_next) p[i].out = kly_v3_scale(p[i].in, -1.0f);
            if (!has_prev) p[i].in = kly_v3_scale(p[i].out, -1.0f);
        } else if (p[i].handle == KLY_SPLINE_HANDLE_ALIGNED) {
            float lo = kly_v3_len(p[i].out), li = kly_v3_len(p[i].in);
            if (lo > 1e-6f) p[i].in = kly_v3_scale(p[i].out, -(li > 1e-6f ? li : lo) / lo);
        }
    }
}

static KlyKdlValue fval(float f) {
    char buf[48];
    kly_format_float(f, buf, sizeof buf);
    return kly_kdl_float(strtod(buf, NULL));
}

static KlyKdlNode *put_point(KlyKdlDoc *doc, KlyKdlNode *parent, KlyVec3 v) {
    KlyKdlNode *pn = kly_kdl_add(doc, parent, "point");
    kly_kdl_arg(doc, pn, fval(v.x));
    kly_kdl_arg(doc, pn, fval(v.y));
    kly_kdl_arg(doc, pn, fval(v.z));
    return pn;
}

void kly_spline_data_write_kdl(const KlySplineData *s, KlyKdlDoc *doc, KlyKdlNode *parent) {
    KlyKdlNode *n = kly_kdl_add(doc, parent, "kspline");
    kly_kdl_prop(doc, n, "version", kly_kdl_int(1));
    kly_kdl_prop(doc, n, "guid", kly_kdl_uint(s->guid));
    kly_kdl_prop(doc, n, "type", kly_kdl_str(doc, type_names[s->type <= KLY_SPLINE_BEZIER ? s->type : 1]));
    kly_kdl_prop(doc, n, "closed", kly_kdl_bool(s->closed));
    uint32_t np = s->points.len;
    for (uint32_t i = 0; i < np; i++) {
        const KlySplinePoint *p = &s->points.data[i];
        KlyKdlNode *pn = put_point(doc, n, p->pos);
        if (p->tilt != 0.0f) kly_kdl_prop(doc, pn, "tilt", fval(p->tilt));
        if (s->type != KLY_SPLINE_BEZIER) continue;
        kly_kdl_prop(doc, pn, "handle", kly_kdl_str(doc, handle_names[p->handle < KLY_SPLINE_HANDLE_COUNT ? p->handle : 2]));
        if (i + 1 < np || s->closed) {
            const KlySplinePoint *nx = &s->points.data[(i + 1) % np];
            put_point(doc, n, kly_v3_add(p->pos, p->out));
            put_point(doc, n, kly_v3_add(nx->pos, nx->in));
        }
    }
}

bool kly_spline_data_read_kdl(const KlyKdlNode *n, KlySplineData *out, KlyStrBuf *err) {
    kly_spline_data_init(out, KLY_SPLINE_CATMULL_ROM);
    if (!n->name || strcmp(n->name, "kspline") != 0 || kly_kdl_as_int(kly_kdl_get_prop(n, "version"), 1) != 1) {
        if (err) kly_sb_appendf(err, "line %u: expected a kspline version=1 node\n", n->line);
        return false;
    }
    const char *type = kly_kdl_as_str(kly_kdl_get_prop(n, "type"), "catmull_rom");
    uint32_t t = UINT32_MAX;
    for (uint32_t i = 0; i < 3; i++)
        if (strcmp(type, type_names[i]) == 0) t = i;
    if (t == UINT32_MAX) {
        if (err) kly_sb_appendf(err, "line %u: unknown spline type %s\n", n->line, type);
        return false;
    }
    out->type = t;
    out->closed = kly_kdl_as_bool(kly_kdl_get_prop(n, "closed"), false);
    out->guid = kly_kdl_as_uint(kly_kdl_get_prop(n, "guid"), 0);
    KlyVec(KlySplinePoint) raw = { 0 };
    bool ok = true;
    kly_kdl_foreach_child(n, c) {
        if (strcmp(c->name, "point") != 0 || c->arg_count != 3 || raw.len >= 65536) {
            ok = false;
            break;
        }
        KlySplinePoint p = { .handle = KLY_SPLINE_HANDLE_FREE };
        float v[3];
        for (uint32_t i = 0; i < 3; i++) {
            const KlyKdlValue *a = kly_kdl_get_arg(c, i);
            double d = kly_kdl_as_float(a, NAN);
            if (!kly_kdl_is_number(a) || !isfinite(d) || fabs(d) > 1e9) ok = false;
            v[i] = (float)d;
        }
        p.pos = kly_v3(v[0], v[1], v[2]);
        double tl = kly_kdl_as_float(kly_kdl_get_prop(c, "tilt"), 0);
        if (!isfinite(tl)) ok = false;
        p.tilt = (float)tl;
        const char *h = kly_kdl_as_str(kly_kdl_get_prop(c, "handle"), "free");
        for (uint32_t i = 0; i < KLY_SPLINE_HANDLE_COUNT; i++)
            if (strcmp(h, handle_names[i]) == 0) p.handle = i;
        kly_vec_push(&raw, p);
    }
    uint32_t np = raw.len;
    bool bez = t == KLY_SPLINE_BEZIER;
    if (!ok || np < 2 || (bez && np % 3 != 1 && !(out->closed && np % 3 == 0 && np >= 6))) {
        if (err) kly_sb_appendf(err, "line %u: a spline needs 2+ finite points (bezier: 3n + 1, closed 3n)\n", n->line);
        kly_vec_free(&raw);
        return false;
    }
    if (!bez) {
        memcpy(&out->points, &raw, sizeof raw); /* the same vector type, declared twice */
        for (uint32_t i = 0; i < np; i++) out->points.data[i].handle = KLY_SPLINE_HANDLE_AUTO;
        kly_spline_data_update(out); /* the handles a switch to bezier starts from */
        return true;
    }
    uint32_t na = (np + 2) / 3;
    for (uint32_t i = 0; i < na; i++) {
        KlySplinePoint a = raw.data[3 * i];
        a.in = a.out = kly_v3(0, 0, 0);
        kly_vec_push(&out->points, a);
    }
    for (uint32_t i = 0; i < na; i++) {
        if (3 * i + 2 >= np) continue; /* the open end, or a closing segment without handles: straight */
        KlySplinePoint *a = &out->points.data[i], *b = &out->points.data[(i + 1) % na];
        a->out = kly_v3_sub(raw.data[3 * i + 1].pos, a->pos);
        b->in = kly_v3_sub(raw.data[3 * i + 2].pos, b->pos);
    }
    kly_vec_free(&raw);
    return true;
}

void kly_spline_data_to_text(const KlySplineData *s, KlyStrBuf *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    kly_spline_data_write_kdl(s, &d, &d.root);
    kly_kdl_write(&d.root, out);
    kly_kdl_free(&d);
}

bool kly_spline_data_load(const char *path, KlySplineData *out) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    const KlyKdlNode *n = kly_kdl_parse_file(&d, path) ? kly_kdl_child(&d.root, "kspline") : NULL;
    KlyStrBuf err = { 0 };
    bool ok = n && kly_spline_data_read_kdl(n, out, &err);
    if (!n) kly_spline_data_init(out, KLY_SPLINE_CATMULL_ROM);
    if (!ok) kly_log_warn("anim: %s: %s", path, err.len ? kly_sb_cstr(&err) : "not a spline");
    kly_sb_free(&err);
    kly_kdl_free(&d);
    return ok;
}

bool kly_spline_data_save(const KlySplineData *s, const char *path) {
    KlyStrBuf sb = { 0 };
    kly_spline_data_to_text(s, &sb);
    bool ok = kly_fs_write(path, kly_sb_cstr(&sb), sb.len);
    kly_sb_free(&sb);
    return ok;
}

KlySpline *kly_spline_read_kdl(const KlyKdlNode *n, uint64_t *guid, KlyStrBuf *err) {
    KlySplineData s;
    KlySpline *sp = NULL;
    if (kly_spline_data_read_kdl(n, &s, err)) {
        sp = kly_spline_data_build(&s);
        if (!sp && err) kly_sb_appendf(err, "line %u: a spline needs 2+ finite points (bezier: 3n + 1)\n", n->line);
        if (sp && guid) *guid = s.guid;
    }
    kly_spline_data_free(&s);
    return sp;
}
