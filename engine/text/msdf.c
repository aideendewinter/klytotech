/* Multi-channel signed distance fields from glyph outlines.
 *
 * A C port of the core of Viktor Chlumsky's msdfgen (MIT): edge segments
 * (line, quadratic, cubic) with signed distance and pseudo-distance, the
 * simple edge colouring (corners split the contour into differently
 * coloured spans so each channel sees a sharp corner) and per-channel
 * nearest-edge distances. Two corrections make the result robust:
 *
 *  - msdfgen's overlapping-contour combiner: each contour keeps its own
 *    nearest edges, and a texel inside several contours takes its distance
 *    from the contours that contain it, so the interior edges of
 *    overlapping contours (variable-font outlines are not merged) leave no
 *    seam or dip in the field.
 *  - Inside/outside comes from the nonzero winding rule on a scanline, not
 *    from edge orientation, and any texel whose MSDF median still disagrees
 *    with it gets the true distance in all three channels (contours wound
 *    the "wrong" way).
 *  - msdfgen's legacy clash correction: texels whose channels would
 *    interpolate into a false edge against a neighbour are flattened to
 *    their median.
 *
 * Everything is double precision with no data-dependent iteration order,
 * so identical outlines give identical bytes. */
#include "text/text_internal.h"

#include <float.h>
#include <math.h>

#define MSDF_PI 3.14159265358979323846

typedef struct V2 {
    double x, y;
} V2;

static inline V2 v2(double x, double y) { return (V2){ x, y }; }
static inline V2 vadd(V2 a, V2 b) { return v2(a.x + b.x, a.y + b.y); }
static inline V2 vsub(V2 a, V2 b) { return v2(a.x - b.x, a.y - b.y); }
static inline V2 vmul(V2 a, double s) { return v2(a.x * s, a.y * s); }
static inline double vdot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
static inline double vcross(V2 a, V2 b) { return a.x * b.y - a.y * b.x; }
static inline double vlen(V2 a) { return sqrt(a.x * a.x + a.y * a.y); }
static inline V2 vnorm(V2 a) {
    double l = vlen(a);
    return l > 0 ? v2(a.x / l, a.y / l) : v2(0, 1);
}
static inline V2 vmix(V2 a, V2 b, double t) { return v2(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t); }
static inline double nonzero_sign(double v) { return v > 0 ? 1.0 : -1.0; }

enum { C_BLACK = 0, C_RED = 1, C_GREEN = 2, C_YELLOW = 3, C_BLUE = 4, C_MAGENTA = 5, C_CYAN = 6, C_WHITE = 7 };

typedef struct Edge {
    uint8_t order;  /* 1 line, 2 quadratic, 3 cubic */
    uint8_t color;
    V2 p[4];
} Edge;

typedef struct Contour {
    uint32_t first, count;
} Contour;

typedef KlyVec(Edge) EdgeVec;
typedef KlyVec(Contour) ContourVec;

typedef struct Shape {
    EdgeVec edges;
    ContourVec contours;
    V2 cur, start;
    bool open;
} Shape;

/* ---- equation solvers (msdfgen) ---- */

static int solve_quadratic(double x[2], double a, double b, double c) {
    if (a == 0 || fabs(b) > 1e12 * fabs(a)) {
        if (b == 0) return 0; /* c == 0 (every x) is treated as no solution */
        x[0] = -c / b;
        return 1;
    }
    double d = b * b - 4 * a * c;
    if (d > 0) {
        d = sqrt(d);
        x[0] = (-b + d) / (2 * a);
        x[1] = (-b - d) / (2 * a);
        return 2;
    }
    if (d == 0) {
        x[0] = -b / (2 * a);
        return 1;
    }
    return 0;
}

static int solve_cubic_normed(double x[3], double a, double b, double c) {
    double a2 = a * a;
    double q = (a2 - 3 * b) / 9;
    double r = (a * (2 * a2 - 9 * b) + 27 * c) / 54;
    double r2 = r * r, q3 = q * q * q;
    a /= 3;
    if (r2 < q3) {
        double t = r / sqrt(q3);
        if (t < -1) t = -1;
        if (t > 1) t = 1;
        t = acos(t);
        q = -2 * sqrt(q);
        x[0] = q * cos(t / 3) - a;
        x[1] = q * cos((t + 2 * MSDF_PI) / 3) - a;
        x[2] = q * cos((t - 2 * MSDF_PI) / 3) - a;
        return 3;
    }
    double u = (r < 0 ? 1 : -1) * cbrt(fabs(r) + sqrt(r2 - q3));
    double v = u == 0 ? 0 : q / u;
    x[0] = (u + v) - a;
    if (u == v || fabs(u - v) < 1e-12 * fabs(u + v)) {
        x[1] = -0.5 * (u + v) - a;
        return 2;
    }
    return 1;
}

static int solve_cubic(double x[3], double a, double b, double c, double d) {
    if (a != 0) {
        double bn = b / a;
        if (fabs(bn) < 1e6) return solve_cubic_normed(x, bn, c / a, d / a);
    }
    return solve_quadratic(x, b, c, d);
}

/* ---- edge segments ---- */

static V2 edge_point(const Edge *e, double t) {
    switch (e->order) {
    case 1: return vmix(e->p[0], e->p[1], t);
    case 2: return vmix(vmix(e->p[0], e->p[1], t), vmix(e->p[1], e->p[2], t), t);
    default: {
        V2 p12 = vmix(e->p[1], e->p[2], t);
        return vmix(vmix(vmix(e->p[0], e->p[1], t), p12, t), vmix(p12, vmix(e->p[2], e->p[3], t), t), t);
    }
    }
}

static V2 edge_direction(const Edge *e, double t) {
    switch (e->order) {
    case 1: return vsub(e->p[1], e->p[0]);
    case 2: {
        V2 d = vmix(vsub(e->p[1], e->p[0]), vsub(e->p[2], e->p[1]), t);
        if (d.x == 0 && d.y == 0) return vsub(e->p[2], e->p[0]);
        return d;
    }
    default: {
        V2 d = vmix(vmix(vsub(e->p[1], e->p[0]), vsub(e->p[2], e->p[1]), t),
                    vmix(vsub(e->p[2], e->p[1]), vsub(e->p[3], e->p[2]), t), t);
        if (d.x == 0 && d.y == 0) {
            if (t == 0) return vsub(e->p[2], e->p[0]);
            if (t == 1) return vsub(e->p[3], e->p[1]);
        }
        return d;
    }
    }
}

static V2 edge_end(const Edge *e) { return e->p[e->order]; }

/* Signed distance with an orthogonality tie-breaker (smaller dot = more
 * orthogonal = the better match when two edges are equally far). */
typedef struct SDist {
    double dist, dot;
} SDist;

static inline bool sd_less(SDist a, SDist b) {
    return fabs(a.dist) < fabs(b.dist) || (fabs(a.dist) == fabs(b.dist) && a.dot < b.dot);
}

static SDist end_result(const Edge *e, double min_dist, double param, V2 qa, V2 qb) {
    if (param >= 0 && param <= 1) return (SDist){ min_dist, 0 };
    if (param < 0.5) return (SDist){ min_dist, fabs(vdot(vnorm(edge_direction(e, 0)), vnorm(qa))) };
    return (SDist){ min_dist, fabs(vdot(vnorm(edge_direction(e, 1)), vnorm(qb))) };
}

static SDist edge_distance(const Edge *e, V2 o, double *param) {
    if (e->order == 1) {
        V2 aq = vsub(o, e->p[0]), ab = vsub(e->p[1], e->p[0]);
        *param = vdot(aq, ab) / vdot(ab, ab);
        V2 eq = vsub(*param > 0.5 ? e->p[1] : e->p[0], o);
        double ep = vlen(eq);
        if (*param > 0 && *param < 1) {
            double l = vlen(ab);
            double ortho = vdot(v2(ab.y / l, -ab.x / l), aq);
            if (fabs(ortho) < ep) return (SDist){ ortho, 0 };
        }
        return (SDist){ nonzero_sign(vcross(aq, ab)) * ep, fabs(vdot(vnorm(ab), vnorm(eq))) };
    }
    V2 qa = vsub(e->p[0], o);
    V2 qb = vsub(edge_end(e), o);
    V2 d0 = edge_direction(e, 0), d1 = edge_direction(e, 1);
    double min_dist = nonzero_sign(vcross(d0, qa)) * vlen(qa);
    *param = -vdot(qa, d0) / vdot(d0, d0);
    double dist_b = vlen(qb);
    if (dist_b < fabs(min_dist)) {
        min_dist = nonzero_sign(vcross(d1, qb)) * dist_b;
        *param = 1 + vdot(vsub(o, edge_end(e)), d1) / vdot(d1, d1);
    }
    if (e->order == 2) {
        V2 ab = vsub(e->p[1], e->p[0]);
        V2 br = vsub(vsub(e->p[2], e->p[1]), ab);
        double a = vdot(br, br), b = 3 * vdot(ab, br), c = 2 * vdot(ab, ab) + vdot(qa, br), d = vdot(qa, ab);
        double t[3];
        int n = solve_cubic(t, a, b, c, d);
        for (int i = 0; i < n; ++i) {
            if (!(t[i] > 0 && t[i] < 1)) continue;
            V2 qe = vadd(vadd(qa, vmul(ab, 2 * t[i])), vmul(br, t[i] * t[i]));
            double dist = vlen(qe);
            if (dist <= fabs(min_dist)) {
                min_dist = nonzero_sign(vcross(vadd(ab, vmul(br, t[i])), qe)) * dist;
                *param = t[i];
            }
        }
        return end_result(e, min_dist, *param, qa, qb);
    }
    /* cubic: Newton iterations from a few starting points */
    V2 ab = vsub(e->p[1], e->p[0]);
    V2 br = vsub(vsub(e->p[2], e->p[1]), ab);
    V2 as = vsub(vsub(vsub(e->p[3], e->p[2]), vsub(e->p[2], e->p[1])), br);
    enum { STARTS = 4, STEPS = 4 };
    for (int i = 0; i <= STARTS; ++i) {
        double t = (double)i / STARTS;
        V2 qe = vadd(vadd(vadd(qa, vmul(ab, 3 * t)), vmul(br, 3 * t * t)), vmul(as, t * t * t));
        for (int step = 0; step < STEPS; ++step) {
            V2 d1v = vadd(vadd(vmul(ab, 3), vmul(br, 6 * t)), vmul(as, 3 * t * t));
            V2 d2v = vadd(vmul(br, 6), vmul(as, 6 * t));
            double den = vdot(d1v, d1v) + vdot(qe, d2v);
            if (den == 0) break;
            t -= vdot(qe, d1v) / den;
            if (t <= 0 || t >= 1) break;
            qe = vadd(vadd(vadd(qa, vmul(ab, 3 * t)), vmul(br, 3 * t * t)), vmul(as, t * t * t));
            double dist = vlen(qe);
            if (dist < fabs(min_dist)) {
                min_dist = nonzero_sign(vcross(d1v, qe)) * dist;
                *param = t;
            }
        }
    }
    return end_result(e, min_dist, *param, qa, qb);
}

/* Beyond an endpoint, the distance to the edge's tangent line (so the
 * channel's field continues straight past a corner). */
static SDist pseudo_distance(const Edge *e, SDist d, V2 o, double param) {
    if (param < 0) {
        V2 dir = vnorm(edge_direction(e, 0));
        V2 aq = vsub(o, e->p[0]);
        if (vdot(aq, dir) < 0) {
            double pd = vcross(aq, dir);
            if (fabs(pd) <= fabs(d.dist)) return (SDist){ pd, 0 };
        }
    } else if (param > 1) {
        V2 dir = vnorm(edge_direction(e, 1));
        V2 bq = vsub(o, edge_end(e));
        if (vdot(bq, dir) > 0) {
            double pd = vcross(bq, dir);
            if (fabs(pd) <= fabs(d.dist)) return (SDist){ pd, 0 };
        }
    }
    return d;
}

/* de Casteljau split at t. */
static void edge_split(const Edge *e, double t, Edge *lo, Edge *hi) {
    int n = e->order;
    V2 tmp[4] = { e->p[0], e->p[1], e->p[2], e->p[3] };
    *lo = *hi = *e;
    for (int k = 0; k <= n; ++k) {
        lo->p[k] = tmp[0];
        hi->p[n - k] = tmp[n - k];
        for (int i = 0; i < n - k; ++i) tmp[i] = vmix(tmp[i], tmp[i + 1], t);
    }
}

/* The part of e between t0 and t1. */
static Edge edge_sub(const Edge *e, double t0, double t1) {
    Edge lo, hi = *e;
    if (t0 > 0) edge_split(e, t0, &lo, &hi);
    if (t1 < 1) edge_split(&hi, (t1 - t0) / (1 - t0), &lo, &hi);
    else lo = hi;
    return lo;
}

/* ---- outline import ---- */

static void shape_close(Shape *s) {
    if (!s->open) return;
    Contour *c = &kly_vec_last(&s->contours);
    if (c->count == 0) s->contours.len--;
    s->open = false;
}

static void shape_edge(Shape *s, uint8_t order, const V2 *p) {
    bool degenerate = true;
    for (int i = 1; i <= order; ++i)
        if (p[i].x != p[0].x || p[i].y != p[0].y) degenerate = false;
    if (degenerate) return;
    Edge e = { order, C_WHITE, { p[0], p[1], order >= 2 ? p[2] : p[1], order >= 3 ? p[3] : p[1] } };
    kly_vec_push(&s->edges, e);
    kly_vec_last(&s->contours).count++;
    s->cur = p[order];
}

static int ol_move(const FT_Vector *to, void *user) {
    Shape *s = user;
    shape_close(s);
    kly_vec_push(&s->contours, ((Contour){ s->edges.len, 0 }));
    s->open = true;
    s->cur = s->start = v2((double)to->x, (double)to->y);
    return 0;
}

static int ol_line(const FT_Vector *to, void *user) {
    Shape *s = user;
    V2 p[2] = { s->cur, v2((double)to->x, (double)to->y) };
    shape_edge(s, 1, p);
    return 0;
}

static int ol_conic(const FT_Vector *c, const FT_Vector *to, void *user) {
    Shape *s = user;
    V2 p[3] = { s->cur, v2((double)c->x, (double)c->y), v2((double)to->x, (double)to->y) };
    shape_edge(s, 2, p);
    return 0;
}

static int ol_cubic(const FT_Vector *c1, const FT_Vector *c2, const FT_Vector *to, void *user) {
    Shape *s = user;
    V2 p[4] = { s->cur, v2((double)c1->x, (double)c1->y), v2((double)c2->x, (double)c2->y),
                v2((double)to->x, (double)to->y) };
    shape_edge(s, 3, p);
    return 0;
}

/* ---- edge colouring (msdfgen edgeColoringSimple) ---- */

static void switch_color(uint8_t *color, uint64_t *seed, uint8_t banned) {
    uint8_t combined = (uint8_t)(*color & banned);
    if (combined == C_RED || combined == C_GREEN || combined == C_BLUE) {
        *color = (uint8_t)(combined ^ C_WHITE);
        return;
    }
    if (*color == C_BLACK || *color == C_WHITE) {
        static const uint8_t start[3] = { C_CYAN, C_MAGENTA, C_YELLOW };
        *color = start[*seed % 3];
        *seed /= 3;
        return;
    }
    uint32_t shifted = (uint32_t)*color << (1 + (*seed & 1));
    *color = (uint8_t)((shifted | shifted >> 3) & C_WHITE);
    *seed >>= 1;
}

static bool is_corner(V2 a, V2 b, double cross_threshold) {
    return vdot(a, b) <= 0 || fabs(vcross(a, b)) > cross_threshold;
}

static int symmetrical_trichotomy(int position, int n) {
    return (int)(3 + 2.875 * position / (n - 1) - 1.4375 + 0.5) - 3;
}

static void color_edges(Shape *s) {
    const double cross_threshold = sin(3.0); /* corners sharper than ~172 degrees */
    uint64_t seed = 0;
    uint8_t color = C_WHITE;
    KlyVec(int) corners = { 0 };
    EdgeVec out = { 0 };
    for (uint32_t ci = 0; ci < s->contours.len; ++ci) {
        Contour *c = &s->contours.data[ci];
        Edge *e = s->edges.data + c->first;
        int m = (int)c->count;
        kly_vec_clear(&corners);
        V2 prev = edge_direction(&e[m - 1], 1);
        for (int i = 0; i < m; ++i) {
            if (is_corner(vnorm(prev), vnorm(edge_direction(&e[i], 0)), cross_threshold)) kly_vec_push(&corners, i);
            prev = edge_direction(&e[i], 1);
        }
        uint32_t first = out.len;
        if (corners.len == 0) {
            switch_color(&color, &seed, C_BLACK);
            for (int i = 0; i < m; ++i) {
                e[i].color = color;
                kly_vec_push(&out, e[i]);
            }
        } else if (corners.len == 1) {
            /* teardrop: three colours around the single corner */
            uint8_t colors[3];
            switch_color(&color, &seed, C_BLACK);
            colors[0] = color;
            colors[1] = C_WHITE;
            switch_color(&color, &seed, C_BLACK);
            colors[2] = color;
            int corner = corners.data[0];
            if (m >= 3) {
                for (int i = 0; i < m; ++i) {
                    Edge x = e[(corner + i) % m];
                    x.color = colors[1 + symmetrical_trichotomy(i, m)];
                    kly_vec_push(&out, x);
                }
            } else {
                /* fewer than three edges: split them in thirds */
                Edge parts[6];
                int np = 0;
                for (int k = 0; k < m; ++k) {
                    const Edge *src = &e[(corner + k) % m];
                    for (int third = 0; third < 3; ++third)
                        parts[np++] = edge_sub(src, third / 3.0, (third + 1) / 3.0);
                }
                for (int i = 0; i < np; ++i) {
                    parts[i].color = np == 3 ? colors[i] : colors[i / 2];
                    kly_vec_push(&out, parts[i]);
                }
            }
        } else {
            int count = (int)corners.len, spline = 0, start = corners.data[0];
            switch_color(&color, &seed, C_BLACK);
            uint8_t initial = color;
            for (int i = 0; i < m; ++i) {
                int index = (start + i) % m;
                if (spline + 1 < count && corners.data[spline + 1] == index) {
                    ++spline;
                    switch_color(&color, &seed, (uint8_t)((spline == count - 1) ? initial : C_BLACK));
                }
                Edge x = e[index];
                x.color = color;
                kly_vec_push(&out, x);
            }
        }
        c->first = first;
        c->count = out.len - first;
    }
    kly_vec_free(&corners);
    kly_vec_free(&s->edges);
    s->edges = out;
}

/* ---- winding (inside test) ---- */

typedef struct Crossing {
    double x;
    int dir;
} Crossing;
typedef KlyVec(Crossing) CrossingVec;

static int crossing_cmp(const void *pa, const void *pb) {
    const Crossing *a = pa, *b = pb;
    if (a->x != b->x) return a->x < b->x ? -1 : 1;
    return a->dir - b->dir;
}

static double poly_y(const Edge *e, double t) { return edge_point(e, t).y; }

/* Crossings of the horizontal line at y with every edge. A crossing at
 * parameter t counts when the edge moves up through [0, 1) or down through
 * (0, 1], so shared vertices count once. */
static void scanline(const Shape *s, double y, CrossingVec *out) {
    kly_vec_clear(out);
    kly_vec_foreach(const Edge, e, &s->edges) {
        double t[3];
        int n;
        const V2 *p = e->p;
        if (e->order == 1) {
            double dy = p[1].y - p[0].y;
            if (dy == 0) continue;
            t[0] = (y - p[0].y) / dy;
            n = 1;
        } else if (e->order == 2) {
            n = solve_quadratic(t, p[0].y - 2 * p[1].y + p[2].y, 2 * (p[1].y - p[0].y), p[0].y - y);
        } else {
            n = solve_cubic(t, -p[0].y + 3 * p[1].y - 3 * p[2].y + p[3].y, 3 * p[0].y - 6 * p[1].y + 3 * p[2].y,
                            -3 * p[0].y + 3 * p[1].y, p[0].y - y);
        }
        for (int i = 0; i < n; ++i) {
            double dy = edge_direction(e, KLY_CLAMP(t[i], 0.0, 1.0)).y;
            if (dy == 0) {
                /* tangent: decide by the curve's motion around t */
                dy = poly_y(e, KLY_MIN(t[i] + 1e-6, 1.0)) - poly_y(e, KLY_MAX(t[i] - 1e-6, 0.0));
                if (dy == 0) continue;
            }
            bool take = dy > 0 ? (t[i] >= 0 && t[i] < 1) : (t[i] > 0 && t[i] <= 1);
            if (take) kly_vec_push(out, ((Crossing){ edge_point(e, t[i]).x, dy > 0 ? 1 : -1 }));
        }
    }
    if (out->len > 1) qsort(out->data, out->len, sizeof(Crossing), crossing_cmp);
}

/* ---- generation ---- */

static inline float median3(float a, float b, float c) { return fmaxf(fminf(a, b), fminf(fmaxf(a, b), c)); }

static bool detect_clash(const float *a, const float *b, float threshold) {
    float a0 = a[0], a1 = a[1], a2 = a[2], b0 = b[0], b1 = b[1], b2 = b[2], tmp;
    if (fabsf(b0 - a0) < fabsf(b1 - a1)) {
        tmp = a0; a0 = a1; a1 = tmp;
        tmp = b0; b0 = b1; b1 = tmp;
    }
    if (fabsf(b1 - a1) < fabsf(b2 - a2)) {
        tmp = a1; a1 = a2; a2 = tmp;
        tmp = b1; b1 = b2; b2 = tmp;
        if (fabsf(b0 - a0) < fabsf(b1 - a1)) {
            tmp = a0; a0 = a1; a1 = tmp;
            tmp = b0; b0 = b1; b1 = tmp;
        }
    }
    return fabsf(b1 - a1) >= threshold && !(b0 == b1 && b0 == b2) && fabsf(a2 - 0.5f) >= fabsf(b2 - 0.5f);
}

static double signed_area(const Shape *s) {
    double a = 0;
    kly_vec_foreach(const Edge, e, &s->edges) {
        /* control polygon; exact enough to tell the outline's orientation */
        for (int i = 0; i < e->order; ++i) a += vcross(e->p[i], e->p[i + 1]);
    }
    return a / 2;
}

/* ---- overlapping-contour combiner (msdfgen OverlappingContourCombiner) ---- */

/* Nearest edges of one contour (or a merge of several): per channel and
 * overall, by true distance. */
typedef struct Selector {
    SDist best[3], all;
    int32_t near[3];
    double param[3];
} Selector;

/* Per-channel pseudo-distances, then the true distance (oriented). */
typedef struct MultiDist {
    double c[4];
} MultiDist;

static void sel_reset(Selector *sl) {
    for (int ch = 0; ch < 3; ++ch) {
        sl->best[ch] = (SDist){ -DBL_MAX, 1 };
        sl->near[ch] = -1;
        sl->param[ch] = 0;
    }
    sl->all = (SDist){ -DBL_MAX, 1 };
}

static void sel_merge(Selector *a, const Selector *b) {
    for (int ch = 0; ch < 3; ++ch)
        if (b->near[ch] >= 0 && sd_less(b->best[ch], a->best[ch])) {
            a->best[ch] = b->best[ch];
            a->near[ch] = b->near[ch];
            a->param[ch] = b->param[ch];
        }
    if (sd_less(b->all, a->all)) a->all = b->all;
}

static MultiDist sel_distance(const Shape *s, const Selector *sl, V2 o, double orient) {
    MultiDist d;
    for (int ch = 0; ch < 3; ++ch)
        d.c[ch] = sl->near[ch] >= 0
                      ? pseudo_distance(&s->edges.data[sl->near[ch]], sl->best[ch], o, sl->param[ch]).dist * orient
                      : -1e30;
    d.c[3] = sl->all.dist == -DBL_MAX ? -1e30 : sl->all.dist * orient;
    return d;
}

static double resolve(MultiDist d) { return fmax(fmin(d.c[0], d.c[1]), fmin(fmax(d.c[0], d.c[1]), d.c[2])); }

/* msdfgen's rule: among contours wound like outer contours (+1) that
 * contain the point, or holes (-1) that exclude it, the nearer group sets
 * the distance (the farthest boundary within it, so an interior edge of an
 * overlap is not taken for the outline), then contours of the other
 * windings may only bring it closer without changing its sign. */
static MultiDist combine(const Shape *s, const Selector *per, const MultiDist *dist, const int *winding, V2 o,
                         double orient) {
    uint32_t n = s->contours.len;
    Selector shape_sel, inner_sel, outer_sel;
    sel_reset(&shape_sel);
    sel_reset(&inner_sel);
    sel_reset(&outer_sel);
    for (uint32_t i = 0; i < n; ++i) {
        double r = resolve(dist[i]);
        sel_merge(&shape_sel, &per[i]);
        if (winding[i] > 0 && r >= 0) sel_merge(&inner_sel, &per[i]);
        if (winding[i] < 0 && r <= 0) sel_merge(&outer_sel, &per[i]);
    }
    MultiDist shape_d = sel_distance(s, &shape_sel, o, orient);
    MultiDist inner_d = sel_distance(s, &inner_sel, o, orient);
    MultiDist outer_d = sel_distance(s, &outer_sel, o, orient);
    double inner = resolve(inner_d), outer = resolve(outer_d);
    MultiDist d;
    int w;
    if (inner >= 0 && fabs(inner) <= fabs(outer)) {
        d = inner_d;
        w = 1;
        for (uint32_t i = 0; i < n; ++i)
            if (winding[i] > 0) {
                double r = resolve(dist[i]);
                if (fabs(r) < fabs(outer) && r > resolve(d)) d = dist[i];
            }
    } else if (outer <= 0 && fabs(outer) < fabs(inner)) {
        d = outer_d;
        w = -1;
        for (uint32_t i = 0; i < n; ++i)
            if (winding[i] < 0) {
                double r = resolve(dist[i]);
                if (fabs(r) < fabs(inner) && r < resolve(d)) d = dist[i];
            }
    } else {
        return shape_d;
    }
    for (uint32_t i = 0; i < n; ++i)
        if (winding[i] != w) {
            double r = resolve(dist[i]), cur = resolve(d);
            if (r * cur >= 0 && fabs(r) < fabs(cur)) d = dist[i];
        }
    if (resolve(d) == resolve(shape_d)) d = shape_d;
    return d;
}

/* +1 for contours wound like the outline's outer contours, -1 for holes. */
static int contour_winding(const Shape *s, const Contour *c, double orient) {
    double a = 0;
    for (uint32_t k = c->first; k < c->first + c->count; ++k) {
        const Edge *e = &s->edges.data[k];
        for (int i = 0; i < e->order; ++i) a += vcross(e->p[i], e->p[i + 1]);
    }
    if (a == 0) return 0;
    return (a > 0 ? -1 : 1) * (int)orient;
}

static inline uint8_t to_byte(float v) {
    v = KLY_CLAMP(v, 0.0f, 1.0f);
    return (uint8_t)lroundf(v * 255.0f);
}

void text_msdf_generate(const FT_Outline *outline, double scale, int32_t left, int32_t top, uint32_t w, uint32_t h,
                        double range, uint8_t *rgba, size_t stride) {
    Shape s = { 0 };
    FT_Outline_Funcs funcs = { ol_move, ol_line, ol_conic, ol_cubic, 0, 0 };
    FT_Outline_Decompose((FT_Outline *)outline, &funcs, &s);
    shape_close(&s);
    for (uint32_t j = 0; j < h; ++j) memset(rgba + j * stride, 0, (size_t)w * 4);
    if (!s.edges.len) {
        kly_vec_free(&s.edges);
        kly_vec_free(&s.contours);
        return;
    }
    color_edges(&s);
    /* Edge orientation decides the per-channel sign: outlines wound
     * counter-clockwise (y up) come out negative inside, so flip them. */
    double orient = signed_area(&s) > 0 ? -1.0 : 1.0;
    uint32_t nc = s.contours.len;
    Selector *per = (Selector *)kly_alloc(sizeof(Selector) * nc);
    MultiDist *per_d = (MultiDist *)kly_alloc(sizeof(MultiDist) * nc);
    int *winding_of = (int *)kly_alloc(sizeof(int) * nc);
    for (uint32_t c = 0; c < nc; ++c) winding_of[c] = contour_winding(&s, &s.contours.data[c], orient);
    float *px = (float *)kly_alloc(sizeof(float) * 4 * (size_t)w * h);
    CrossingVec xs = { 0 };
    const double to_px = scale / range; /* font units -> normalised distance */
    /* Scanlines are nudged off pixel centres so they never pass exactly
     * through a vertex (vertices sit on the integer font-unit grid). */
    const double nudge = 1.0 / 4096.0;
    for (uint32_t j = 0; j < h; ++j) {
        double y = ((double)top - (double)j - 0.5) / scale;
        scanline(&s, y + nudge, &xs);
        uint32_t xi = 0;
        int winding = 0;
        for (uint32_t i = 0; i < w; ++i) {
            V2 o = v2(((double)left + (double)i + 0.5) / scale, y);
            while (xi < xs.len && xs.data[xi].x < o.x) winding += xs.data[xi++].dir;
            bool inside = winding != 0;
            for (uint32_t c = 0; c < nc; ++c) {
                const Contour *ct = &s.contours.data[c];
                Selector *sl = &per[c];
                sel_reset(sl);
                for (uint32_t k = ct->first; k < ct->first + ct->count; ++k) {
                    const Edge *e = &s.edges.data[k];
                    double t;
                    SDist d = edge_distance(e, o, &t);
                    if (sd_less(d, sl->all)) sl->all = d;
                    for (int ch = 0; ch < 3; ++ch) {
                        if (!(e->color & (1u << ch)) || !sd_less(d, sl->best[ch])) continue;
                        sl->best[ch] = d;
                        sl->near[ch] = (int32_t)k;
                        sl->param[ch] = t;
                    }
                }
                per_d[c] = sel_distance(&s, sl, o, orient);
            }
            MultiDist md = combine(&s, per, per_d, winding_of, o, orient);
            float *out = px + 4 * ((size_t)j * w + i);
            for (int ch = 0; ch < 3; ++ch) out[ch] = (float)(md.c[ch] * to_px + 0.5);
            double sd = fabs(md.c[3]) * (inside ? 1.0 : -1.0);
            out[3] = (float)(sd * to_px + 0.5);
            /* The median must agree with the winding rule; where it doesn't
             * (wrongly wound or overlapping contours), use the true distance. */
            float med = median3(out[0], out[1], out[2]);
            if ((med > 0.5f) != inside) out[0] = out[1] = out[2] = out[3];
        }
    }
    /* Clash correction against the four neighbours. */
    const float threshold = (float)(1.001 / range);
    uint8_t *clash = (uint8_t *)kly_calloc((size_t)w * h, 1);
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            const float *a = px + 4 * ((size_t)j * w + i);
            if ((i > 0 && detect_clash(a, a - 4, threshold)) || (i + 1 < w && detect_clash(a, a + 4, threshold)) ||
                (j > 0 && detect_clash(a, a - 4 * (size_t)w, threshold)) ||
                (j + 1 < h && detect_clash(a, a + 4 * (size_t)w, threshold)))
                clash[(size_t)j * w + i] = 1;
        }
    for (size_t k = 0; k < (size_t)w * h; ++k) {
        if (!clash[k]) continue;
        float *p = px + 4 * k;
        p[0] = p[1] = p[2] = median3(p[0], p[1], p[2]);
    }
    for (uint32_t j = 0; j < h; ++j)
        for (uint32_t i = 0; i < w; ++i) {
            const float *p = px + 4 * ((size_t)j * w + i);
            uint8_t *dst = rgba + j * stride + 4 * (size_t)i;
            for (int ch = 0; ch < 4; ++ch) dst[ch] = to_byte(p[ch]);
        }
    kly_free(clash);
    kly_free(px);
    kly_free(per);
    kly_free(per_d);
    kly_free(winding_of);
    kly_vec_free(&xs);
    kly_vec_free(&s.edges);
    kly_vec_free(&s.contours);
}
