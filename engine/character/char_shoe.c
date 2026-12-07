/* Shoes: a mesh of their own, lofted over each body's foot.
 *
 * A shoe is sections across the foot from the heel's pole to the toe's,
 * each a row of vertices from one welt up over the top to the other, and
 * a flat sole between the welts. Behind the cuff and in front of it the
 * sections close over the top; across the cuff they stop at its ring, a
 * level ellipse round the leg at the ankle's height plus 3 cm, so the
 * leg comes out of a clean opening. The topology, its UVs and its levels
 * of detail are the same on every body (made once, on the template);
 * each bake places the sections over its own foot:
 *
 * - the foot's shell (the skin out by CHAR_SHOE_UPPER) below the
 *   cuff, in bins along the foot and round each bin's centre: the
 *   farthest shell point each way, so the shoe follows the skin's own
 *   height column by column over the instep and hugs its sides; over the
 *   toes the bins are widened along and round the foot and made convex,
 *   so the toe box is one rounded shape over the toes and their gaps;
 * - smoothed along the foot and round it, then grown wherever a shell
 *   point would still be outside;
 * - rounded to a pole over the heel's last few centimetres and the toe's
 *   last 3.5, closing towards a point a little above the sole (the
 *   toe's spring);
 * - each section's row spread by arc length (the first step above the
 *   welt a fixed band: the sole's edge), the sections spread along the
 *   foot by the arc length of the shoe's profile (denser where the caps
 *   and the instep turn).
 *
 * The sole is flat, CHAR_SHOE_SOLE below the foot's lowest skin (the
 * bake lifts a shod body by as much, char_bake.c).
 *
 * Skinned to the foot, the toe past the ball and the shin at the cuff
 * (the cuff takes the leg skin's own weights there); bound for morphs to
 * the foot's triangles, never the toes'. Every length is the foot's: the
 * template's scaled by the body's foot length over the template's. */
#include "character_internal.h"
#include "kly/job.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- layout ---- */

#define SH_NH 8 /* sections behind the cuff (the heel) */
#define SH_NC 12 /* across it */
#define SH_NF 24 /* in front of it (the instep and the toe box) */
#define SH_N (SH_NH + SH_NC + SH_NF)
#define SH_IB SH_NH /* the cuff's back */
#define SH_IF (SH_NH + SH_NC) /* its front */
#define SH_HALF 12 /* steps up each side, welt to top */
#define SH_M (2 * SH_HALF)
#define SH_K 8 /* steps across the sole */
#define SH_UPPER ((SH_N + 1) * (SH_M + 1))
#define SH_SLIT (SH_NC - 1)
#define SH_SOLE ((SH_N + 1) * (SH_K + 1))
#define SH_NV (SH_UPPER + SH_SLIT + SH_SOLE)
_Static_assert(SH_NV == CHAR_SHOE_NV, "shoe layout");

const float CHAR_UV_SHOE[2][4] = { { 0.905f, 0.005f, 0.995f, 0.590f }, { 0.905f, 0.600f, 0.995f, 0.830f } };
const float CHAR_SHOE_T_CUFF[2] = { (float)SH_IB / (float)SH_N, (float)SH_IF / (float)SH_N };
const float CHAR_SHOE_T_BALL = 0.63f; /* (the template's ball, at its section spacing) */
const float CHAR_SHOE_T_TOECAP = 0.842f; /* (the toe cap's seam over the top, about 1.2 cm from the template's tip) */
const float CHAR_SHOE_R_BAND = 1.0f - 1.0f / (float)SH_HALF;

/* Upper vertex (i, j) of a foot's block; at the top of a section across
 * the cuff (j = SH_HALF), right picks the +x side's. */
static uint32_t sh_up(int i, int j, bool right) {
    if (j == SH_HALF && right && i > SH_IB && i < SH_IF) return (uint32_t)(SH_UPPER + i - SH_IB - 1);
    return (uint32_t)(i * (SH_M + 1) + j);
}
static uint32_t sh_sole(int i, int k) { return (uint32_t)(SH_UPPER + SH_SLIT + i * (SH_K + 1) + k); }

bool char_shoe_is(const CharAttach *a) { return a->shoe.skin[0].len || a->shoe.skin[1].len; }

/* ---- the fit ---- */

#define SB 48 /* bins along the foot */
#define SA 96 /* round each */
#define SH_SAMPLES 96 /* along each side of a section, for its arc length */

typedef struct ShoeFit {
    KlyVec3 heel, ax, lat; /* s along ax from the heel, x along lat, y up */
    float F;               /* the foot's scale */
    float s0, s1, step;    /* the shell's ends along the foot, the bins' length */
    float ys, yc, ya;      /* sole, cuff, ankle */
    float sball;
    float sc, xc, as, ac;  /* the cuff: centre, semi-axes along and across */
    float beg, hcap, tcap, end; /* the heel's pole and its cap's end, the toe cap's start and its pole */
    float lift[2];         /* the top raised to the cuff at its back and front */
    float cxh[SB], cy[SB], wl[SB], wr[SB];
    float R[SB][SA];
    float T[SB][SA], U[SB][SA], need[SB][SA]; /* scratch */
} ShoeFit;

static float tab(const ShoeFit *f, const float *v, float s) {
    float u = cm_clamp((s - f->s0) / f->step - 0.5f, 0.0f, (float)(SB - 1));
    int k = KLY_MIN((int)u, SB - 2);
    u -= (float)k;
    return v[k] + (v[k + 1] - v[k]) * u;
}

static float fit_sb(const ShoeFit *f) { return f->sc - f->as; }
static float fit_sf(const ShoeFit *f) { return f->sc + f->as; }

/* How far the sections' centres are drawn to the cuff's (1 across it). */
static float fit_wc(const ShoeFit *f, float s) {
    float d = s < fit_sb(f) ? fit_sb(f) - s : s > fit_sf(f) ? s - fit_sf(f) : 0.0f;
    return 1.0f - cm_smoothstep(0.0f, 0.025f * f->F, d);
}

static void fit_centre(const ShoeFit *f, float s, float *cx, float *cy) {
    *cx = cm_lerp(tab(f, f->cxh, s), f->xc, fit_wc(f, s));
    *cy = tab(f, f->cy, s);
}

/* Where fit_R reads R at (s, th): rows k, k + 1 (u between them) and
 * columns a0, a1 (v between them). */
typedef struct FitAt {
    int k, a0, a1;
    float u, v;
} FitAt;

static FitAt fit_at(const ShoeFit *f, float s, float th) {
    FitAt q;
    float u = cm_clamp((s - f->s0) / f->step - 0.5f, 0.0f, (float)(SB - 1));
    q.k = KLY_MIN((int)u, SB - 2);
    q.u = u - (float)q.k;
    float w = (th + KLY_PI) * ((float)SA / (2.0f * KLY_PI)) - 0.5f;
    w -= floorf(w / (float)SA) * (float)SA;
    q.a0 = KLY_MIN((int)w, SA - 1), q.a1 = (q.a0 + 1) % SA;
    q.v = w - (float)q.a0;
    return q;
}

static float fit_R_at(const ShoeFit *f, const FitAt *q) {
    int k = q->k, a0 = q->a0, a1 = q->a1;
    float u = q->u, v = q->v;
    float r0 = f->R[k][a0] + (f->R[k][a1] - f->R[k][a0]) * v, r1 = f->R[k + 1][a0] + (f->R[k + 1][a1] - f->R[k + 1][a0]) * v;
    return r0 + (r1 - r0) * u;
}

static float fit_R(const ShoeFit *f, float s, float th) {
    FitAt q = fit_at(f, s, th);
    return fit_R_at(f, &q);
}

/* The caps: the sections' scale about the point they close towards, a
 * quarter ellipse over the heel's and a fuller superellipse (power
 * SH_TOE_P) over the toe's, which keeps the toe box round to near its
 * end rather than drawing it to a point. */
#define SH_TOE_P 3.0f
static float fit_g(const ShoeFit *f, float s) {
    float t = 0;
    if (s > f->tcap) t = (s - f->tcap) / (f->end - f->tcap);
    else if (s < f->hcap) t = (f->hcap - s) / (f->hcap - f->beg);
    t = cm_saturate(t);
    if (s > f->tcap) return cm_cbrt(fmaxf(1.0f - t * t * t, 0.0f));
    return sqrtf(fmaxf(1.0f - t * t, 0.0f));
}

/* The point the caps close towards, above the sole: the toe's halfway
 * from 8 mm (its spring) up to the section's centre, so its end is a
 * dome rather than a slope down to the sole; the heel's 3 mm. */
static float fit_py(const ShoeFit *f, float s) {
    if (s > f->tcap) {
        float cx, cy, spring = f->ys + 0.008f * f->F;
        fit_centre(f, s, &cx, &cy);
        return spring + 0.5f * fmaxf(cy - spring, 0.0f);
    }
    return f->ys + (s < f->hcap ? 0.003f : 0.0f) * f->F;
}
/* Over the toes (0 behind the ball). */
static float fit_tz(const ShoeFit *f, float s) { return cm_smoothstep(f->sball - 0.03f * f->F, f->sball, s); }

static int fit_bin(const ShoeFit *f, float s) { return KLY_MAX(0, KLY_MIN((int)((s - f->s0) / f->step), SB - 1)); }
static float fit_bin_s(const ShoeFit *f, int k) { return f->s0 + ((float)k + 0.5f) * f->step; }
static int fit_abin(float th) {
    int a = (int)((th + KLY_PI) * ((float)SA / (2.0f * KLY_PI)));
    return ((a % SA) + SA) % SA;
}

/* v smoothed along the foot: passes of (1/4, 1/2, 1/4), each bin moving
 * by its share mu (NULL: all of it). */
static void smooth_s(float *v, int stride, int passes, const float *mu) {
    float t[SB];
    for (int it = 0; it < passes; ++it) {
        for (int k = 0; k < SB; ++k) {
            float a = v[KLY_MAX(k - 1, 0) * stride], b = v[k * stride], c = v[KLY_MIN(k + 1, SB - 1) * stride];
            t[k] = b + (mu ? mu[k] : 1.0f) * (0.25f * a + 0.25f * c - 0.5f * b);
        }
        for (int k = 0; k < SB; ++k) v[k * stride] = t[k];
    }
}

static void smooth_a(float *row, int passes, float mu) {
    float t[SA];
    for (int it = 0; it < passes; ++it) {
        for (int a = 0; a < SA; ++a) t[a] = row[a] + mu * (0.25f * row[(a + SA - 1) % SA] + 0.25f * row[(a + 1) % SA] - 0.5f * row[a]);
        memcpy(row, t, sizeof t);
    }
}

/* Shell points in the foot's frame (y0: the plain skin's height there). */
typedef struct ShoePts {
    float *s, *x, *y, *y0;
    uint32_t *v;
    uint32_t n;
} ShoePts;

/* A shell point below the cuff (in) as the hull sees it: its bin k
 * along the foot, its distance h from the bin's centre (bcx, bcy) and
 * bin ha round it; as the growth sees it, its distance r from its
 * section's centre with the caps undone, its bin a round that and where
 * fit_R reads the hull there. */
typedef struct ShoeBin {
    FitAt at;
    float h, r;
    int k, ha, a;
    bool in;
} ShoeBin;

typedef struct BinJob {
    const ShoeFit *f;
    const ShoePts *pt;
    const float *bcx, *bcy;
    ShoeBin *bin;
} BinJob;

/* Shell points begin .. end binned: each its own. */
static void bin_job(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const BinJob *j = ctx;
    const ShoeFit *f = j->f;
    const ShoePts *pt = j->pt;
    for (uint32_t i = begin; i < end; ++i) {
        ShoeBin *q = &j->bin[i];
        q->in = !(pt->y[i] > f->yc);
        if (!q->in) continue;
        float s = pt->s[i];
        q->k = fit_bin(f, s);
        float hx = pt->x[i] - j->bcx[q->k], hy = pt->y[i] - j->bcy[q->k];
        q->ha = fit_abin(cm_atan2(hy, hx));
        q->h = sqrtf(hx * hx + hy * hy);
        float g = fmaxf(fit_g(f, s), 0.05f), cx, cy;
        fit_centre(f, s, &cx, &cy);
        float py = fit_py(f, s), x = cx + (pt->x[i] - cx) / g, y = py + (pt->y[i] - py) / g;
        float dx = x - cx, dy = y - cy, th = cm_atan2(dy, dx);
        q->r = sqrtf(dx * dx + dy * dy);
        q->a = fit_abin(th);
        q->at = fit_at(f, s, th);
    }
}

/* Row k of the hull widened round each bin (more over the toes; tz: how
 * far over them each row is), into T. */
static void row_widen(ShoeFit *f, const float *tz, int k) {
    int r = 1 + (int)(2.0f * tz[k] + 0.5f);
    for (int a = 0; a < SA; ++a) {
        float m = f->R[k][a];
        for (int d2 = -r; d2 <= r; ++d2) m = fmaxf(m, f->R[k][(a + d2 + SA) % SA]);
        f->T[k][a] = m;
    }
}

/* The hull's rows, each its own: rowok, whether each row has bins
 * enough; bc, bs: the bins' directions. */
typedef struct RowsJob {
    ShoeFit *f;
    const float *tz;
    bool *rowok;
    float bc[SA], bs[SA];
} RowsJob;

/* Rows begin .. end: their empty bins filled between the nearest filled
 * ones round the row, then widened round each bin. */
static void rows_fill_job(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const RowsJob *j = ctx;
    ShoeFit *f = j->f;
    for (int k = (int)begin; k < (int)end; ++k) {
        float *row = f->R[k];
        int first = -1, nf = 0;
        for (int a = 0; a < SA; ++a)
            if (row[a] >= 0) nf++, first = first < 0 ? a : first;
        j->rowok[k] = nf >= 3;
        if (!j->rowok[k]) continue;
        /* (each bin's nearest filled one each way round, and how far) */
        int pa[SA], qa[SA], dp[SA], dq[SA];
        for (int i = 0, p = first; i < SA; ++i) {
            int a = (first + i) % SA;
            if (row[a] >= 0) p = a;
            pa[a] = p, dp[a] = (a - p + SA) % SA;
        }
        for (int i = 0, q = first; i < SA; ++i) {
            int a = (first - i + SA) % SA;
            if (row[a] >= 0) q = a;
            qa[a] = q, dq[a] = (q - a + SA) % SA;
        }
        float out[SA];
        for (int a = 0; a < SA; ++a) {
            if (row[a] >= 0) {
                out[a] = row[a];
                continue;
            }
            int p = pa[a], q = qa[a];
            out[a] = row[p] + (row[q] - row[p]) * (float)dp[a] / (float)(dp[a] + dq[a]);
        }
        memcpy(row, out, sizeof out);
        row_widen(f, j->tz, k);
    }
}

/* Rows begin .. end: widened along the foot over the toes (from T), made
 * convex round each section over them, then smoothed round it. */
static void rows_shape_job(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const RowsJob *j = ctx;
    ShoeFit *f = j->f;
    const float *tz = j->tz, *bc = j->bc, *bs = j->bs;
    for (int k = (int)begin; k < (int)end; ++k) {
        int r = (int)(tz[k] * 0.01f * f->F / f->step + 0.5f);
        for (int a = 0; a < SA; ++a) {
            float m = f->T[k][a];
            for (int k2 = KLY_MAX(0, k - r); k2 <= KLY_MIN(SB - 1, k + r); ++k2) m = fmaxf(m, f->T[k2][a]);
            f->R[k][a] = m;
        }
        if (tz[k] > 0) {
            float out[SA], px[SA], py[SA];
            for (int a = 0; a < SA; ++a) px[a] = f->R[k][a] * bc[a], py[a] = f->R[k][a] * bs[a];
            for (int a = 0; a < SA; ++a) {
                float best = f->R[k][a], dx = bc[a], dy = bs[a];
                for (int d2 = 1; d2 <= 10; ++d2) {
                    int a1 = (a + SA - d2) % SA, a2 = (a + d2) % SA;
                    float x1 = px[a1], y1 = py[a1], x2 = px[a2], y2 = py[a2];
                    float den = dx * (y2 - y1) - dy * (x2 - x1);
                    if (den > 1e-9f) best = fmaxf(best, (x1 * y2 - y1 * x2) / den);
                }
                out[a] = cm_lerp(f->R[k][a], best, tz[k]);
            }
            memcpy(f->R[k], out, sizeof out);
        }
        smooth_a(f->R[k], 3, cm_lerp(0.4f, 1.0f, tz[k]));
    }
}

/* The fit for one foot (side sd) over shell points pt; false when the
 * foot has too few of them. Its passes over the shell points and the
 * hull's rows split across js's workers (NULL: none), each point and
 * row its own. */
static bool fit_make(ShoeFit *f, KlyJobSystem *js, const CharPose *ps, int sd, float len, float len0, KlyVec3 heel, KlyVec3 ax, KlyVec3 lat,
                     const ShoePts *pt) {
    memset(f, 0, sizeof *f);
    int lo = sd ? J_LEG_OFFSET : 0;
    if (!(len > 1e-4f) || !(len0 > 1e-4f)) return false;
    f->heel = heel, f->ax = ax, f->lat = lat;
    float F = f->F = len / len0;
    f->ya = ps->joint[J_FOOT_L + lo].y;
    f->yc = f->ya + 0.03f * F;
    f->sball = kly_v3_dot(kly_v3_sub(ps->joint[J_TOE_L + lo], heel), f->ax);
    /* the hull's extent: the shell below the cuff */
    f->s0 = 1e9f, f->s1 = -1e9f, f->ys = 1e9f;
    uint32_t nh = 0;
    for (uint32_t i = 0; i < pt->n; ++i) {
        if (pt->y[i] > f->yc) continue;
        f->s0 = fminf(f->s0, pt->s[i]), f->s1 = fmaxf(f->s1, pt->s[i]), f->ys = fminf(f->ys, pt->y0[i]);
        nh++;
    }
    if (nh < 32 || !(f->s1 - f->s0 > 0.05f * F)) return false;
    /* the sole: its depth below the foot's lowest skin, whatever the
     * upper's offset (the bake lifts a shod body by as much) */
    f->ys -= CHAR_SHOE_SOLE * ps->scale;
    f->s1 += 1e-4f * F;
    f->step = (f->s1 - f->s0) / (float)SB;
    /* per bin: lateral extent and top */
    float e0[SB], e1[SB], top[SB];
    bool ok[SB];
    for (int k = 0; k < SB; ++k) e0[k] = 1e9f, e1[k] = -1e9f, top[k] = -1e9f, ok[k] = false;
    for (uint32_t i = 0; i < pt->n; ++i) {
        if (pt->y[i] > f->yc) continue;
        int k = fit_bin(f, pt->s[i]);
        e0[k] = fminf(e0[k], pt->x[i]), e1[k] = fmaxf(e1[k], pt->x[i]), top[k] = fmaxf(top[k], pt->y[i]), ok[k] = true;
    }
    for (int k = 1; k < SB; ++k)
        if (!ok[k] && ok[k - 1]) e0[k] = e0[k - 1], e1[k] = e1[k - 1], top[k] = top[k - 1], ok[k] = true;
    for (int k = SB - 2; k >= 0; --k)
        if (!ok[k] && ok[k + 1]) e0[k] = e0[k + 1], e1[k] = e1[k + 1], top[k] = top[k + 1], ok[k] = true;
    /* the cuff: an ellipse round the shell's ring at its height, grown
     * until it holds all of it */
    {
        float smin = 1e9f, smax = -1e9f, xmin = 1e9f, xmax = -1e9f;
        uint32_t nb = 0;
        for (uint32_t i = 0; i < pt->n; ++i) {
            if (fabsf(pt->y[i] - f->yc) > 0.01f * F) continue;
            smin = fminf(smin, pt->s[i]), smax = fmaxf(smax, pt->s[i]), xmin = fminf(xmin, pt->x[i]), xmax = fmaxf(xmax, pt->x[i]);
            nb++;
        }
        if (nb >= 4 && smax - smin > 0.01f * F && xmax - xmin > 0.01f * F) {
            f->sc = 0.5f * (smin + smax), f->xc = 0.5f * (xmin + xmax), f->as = 0.5f * (smax - smin), f->ac = 0.5f * (xmax - xmin);
            float grow = 1.0f;
            for (uint32_t i = 0; i < pt->n; ++i) {
                if (fabsf(pt->y[i] - f->yc) > 0.01f * F) continue;
                float u = (pt->s[i] - f->sc) / f->as, w = (pt->x[i] - f->xc) / f->ac;
                grow = fmaxf(grow, sqrtf(u * u + w * w));
            }
            f->as *= grow, f->ac *= grow;
        } else {
            KlyVec3 r = kly_v3_sub(ps->joint[J_FOOT_L + lo], heel);
            f->sc = kly_v3_dot(r, f->ax), f->xc = kly_v3_dot(r, f->lat), f->as = 0.045f * F, f->ac = 0.04f * F;
        }
        /* (inside the foot's length: some heel behind it, the instep and
         * toes in front) */
        float sb = fmaxf(f->sc - f->as, f->s0 + 0.012f * F), sf = fminf(f->sc + f->as, f->s1 - 0.08f * F);
        if (!(sf - sb > 0.02f * F)) return false;
        f->sc = 0.5f * (sb + sf), f->as = 0.5f * (sf - sb);
    }
    /* the sections' centres: across the cuff its centre, elsewhere the
     * middle of the foot's width; 0.4 of the way up */
    for (int k = 0; k < SB; ++k) {
        f->cxh[k] = 0.5f * (e0[k] + e1[k]);
        f->cy[k] = f->ys + fmaxf(0.4f * (top[k] - f->ys), 0.006f * F);
        f->wl[k] = e0[k], f->wr[k] = e1[k];
    }
    smooth_s(f->cxh, 1, 6, NULL);
    smooth_s(f->cy, 1, 6, NULL);
    /* the caps */
    f->beg = f->s0 - 0.004f * F;
    f->end = f->s1 + 0.004f * F;
    f->tcap = f->s1 - 0.035f * F;
    f->hcap = fminf(f->s0 + 0.025f * F, fit_sb(f));
    /* the shell points binned */
    float bcx[SB], bcy[SB]; /* (the bins' centres) */
    for (int k = 0; k < SB; ++k) fit_centre(f, fit_bin_s(f, k), &bcx[k], &bcy[k]);
    ShoeBin *bin = kly_alloc(sizeof(ShoeBin) * (pt->n + 1));
    BinJob bj = { f, pt, bcx, bcy, bin };
    kly_job_parallel_for(js, pt->n, 128, bin_job, &bj);
    /* the hull round each bin's centre */
    for (int k = 0; k < SB; ++k)
        for (int a = 0; a < SA; ++a) f->R[k][a] = -1.0f;
    for (uint32_t i = 0; i < pt->n; ++i)
        if (bin[i].in) f->R[bin[i].k][bin[i].ha] = fmaxf(f->R[bin[i].k][bin[i].ha], bin[i].h);
    /* empty bins: between the nearest filled ones round the row (and
     * the row widened round each bin, below); an empty row: the one
     * before it (or after) */
    float tz[SB];
    for (int k = 0; k < SB; ++k) tz[k] = fit_tz(f, fit_bin_s(f, k));
    bool rowok[SB];
    RowsJob rj = { f, tz, rowok, { 0 }, { 0 } };
    kly_job_parallel_for(js, SB, 8, rows_fill_job, &rj);
    for (int k = 1; k < SB; ++k)
        if (!rowok[k] && rowok[k - 1]) memcpy(f->R[k], f->R[k - 1], sizeof f->R[k]), row_widen(f, tz, k), rowok[k] = true;
    for (int k = SB - 2; k >= 0; --k)
        if (!rowok[k] && rowok[k + 1]) memcpy(f->R[k], f->R[k + 1], sizeof f->R[k]), row_widen(f, tz, k), rowok[k] = true;
    if (!rowok[0]) {
        kly_free(bin);
        return false;
    }
    /* widened: round each bin (more over the toes) and along the foot
     * over the toes (a centre's centimetre each way: their steps); over
     * the toes convex round each section (no dip between the toes); then
     * smoothed round each section and along the foot (more over the toes;
     * little near the cuff, whose opening would spread) */
    {
        float L0[SB], L1[SB];
        for (int k = 0; k < SB; ++k) {
            int r = (int)((0.003f + 0.007f * tz[k]) * F / f->step + 0.5f);
            L0[k] = f->wl[k], L1[k] = f->wr[k];
            for (int k2 = KLY_MAX(0, k - r); k2 <= KLY_MIN(SB - 1, k + r); ++k2) L0[k] = fminf(L0[k], f->wl[k2]), L1[k] = fmaxf(L1[k], f->wr[k2]);
        }
        memcpy(f->wl, L0, sizeof L0);
        memcpy(f->wr, L1, sizeof L1);
    }
    for (int a = 0; a < SA; ++a) {
        float th = -KLY_PI + ((float)a + 0.5f) * (2.0f * KLY_PI / (float)SA);
        rj.bc[a] = cm_cos(th), rj.bs[a] = cm_sin(th);
    }
    kly_job_parallel_for(js, SB, 8, rows_shape_job, &rj);
    float mu[SB];
    for (int k = 0; k < SB; ++k) mu[k] = cm_lerp(0.3f, 1.0f, tz[k]);
    float sl = 0.012f * F / f->step;
    int passes = KLY_MIN((int)(2.0f * sl * sl), 200);
    for (int a = 0; a < SA; ++a) smooth_s(&f->R[0][a], SA, passes, mu);
    smooth_s(f->wl, 1, passes, mu);
    smooth_s(f->wr, 1, passes, mu);
    /* grown wherever a shell point is still outside (twice: what the
     * first growth's smoothing left) */
    float(*need)[SA] = f->need;
    for (int it = 0; it < 3; ++it) {
        bool any = false, hot[SB] = { false }; /* (rows with some need) */
        for (int k = 0; k < SB; ++k)
            for (int a = 0; a < SA; ++a) need[k][a] = 1.0f;
        for (uint32_t i = 0; i < pt->n; ++i) {
            if (!bin[i].in) continue;
            float r = bin[i].r, Rm = fit_R_at(f, &bin[i].at);
            if (r > Rm * 1.0001f && Rm > 0) {
                need[bin[i].k][bin[i].a] = fmaxf(need[bin[i].k][bin[i].a], r / Rm * 1.002f);
                any = true, hot[bin[i].k] = true;
            }
        }
        if (!any) break;
        /* (the most of each bin's 5 x 5 round it: round the section,
         * then along the foot; 1 away from any need) */
        float(*T)[SA] = f->T, (*U)[SA] = f->U;
        for (int k = 0; k < SB; ++k)
            for (int a = 0; a < SA; ++a) {
                float m = 1.0f;
                if (hot[k])
                    for (int d2 = -2; d2 <= 2; ++d2) m = fmaxf(m, need[k][(a + d2 + SA) % SA]);
                U[k][a] = m;
            }
        for (int k = 0; k < SB; ++k) {
            bool near = false;
            for (int k2 = KLY_MAX(0, k - 2); k2 <= KLY_MIN(SB - 1, k + 2); ++k2) near = near || hot[k2];
            if (!near) {
                for (int a = 0; a < SA; ++a) T[k][a] = 1.0f;
                continue;
            }
            for (int a = 0; a < SA; ++a) {
                float m = 1.0f;
                for (int k2 = KLY_MAX(0, k - 2); k2 <= KLY_MIN(SB - 1, k + 2); ++k2) m = fmaxf(m, U[k2][a]);
                T[k][a] = m;
            }
        }
        for (int k = 0; k < SB; ++k) smooth_a(T[k], 2, 1.0f);
        for (int a = 0; a < SA; ++a) smooth_s(&T[0][a], SA, 2, NULL);
        for (int k = 0; k < SB; ++k)
            for (int a = 0; a < SA; ++a) f->R[k][a] *= fmaxf(T[k][a], 1.0f);
    }
    kly_free(bin);
    /* the top lifted to the cuff at its back and front */
    for (int e = 0; e < 2; ++e) {
        float s = e ? fit_sf(f) : fit_sb(f), cx, cy;
        fit_centre(f, s, &cx, &cy);
        f->lift[e] = (f->yc - cy) - fit_R(f, s, 0.5f * KLY_PI);
    }
    return true;
}

/* ---- sections ---- */

/* One side of section s (g its scale, (cx, cy) its centre, (bx, ys) the
 * point it scales about): from its welt w (local x, on the sole) at angle
 * tw round to angle te, where the radius is changed by de (the cuff's
 * point, the top lifted); out: SH_HALF + 1 points (x, y), the welt first,
 * then the welt band's top, then evenly by arc length. */
static void sh_side(const ShoeFit *f, float s, float g, float cx, float cy, float w, float tw, float te, float de, float *ox, float *oy) {
    float dw = sqrtf((w - cx) * (w - cx) + (f->ys - cy) * (f->ys - cy)) - fit_R(f, s, tw);
    float X[SH_SAMPLES + 1], Y[SH_SAMPLES + 1], L[SH_SAMPLES + 1], py = fit_py(f, s), sole = py + g * (f->ys - py);
    for (int q = 0; q <= SH_SAMPLES; ++q) {
        float ph = (float)q / (float)SH_SAMPLES, th = tw + (te - tw) * ph;
        /* (an end inside the hull: the side up the hull to the cuff's
         * height, then in along it to the end, not into the hull) */
        float r = fit_R(f, s, th), d = q == SH_SAMPLES ? de : fmaxf(de, 0.0f);
        r = fmaxf(r + dw * (1.0f - cm_smoothstep(0.0f, 0.35f, ph)) + d * cm_smoothstep(0.6f, 1.0f, ph), 0.2f * r);
        float x = cx + r * cm_cos(th), y = cy + r * cm_sin(th);
        if (q == 0) x = w, y = f->ys;
        x = cx + g * (x - cx), y = py + g * (y - py);
        /* no higher than the cuff: rounded into it (a shoulder over the
         * ankle a collar's rounded edge, not a fold), but for the end */
        if (q < SH_SAMPLES) {
            float k = 0.006f * f->F, h = fmaxf(k - fabsf(y - f->yc), 0.0f) / k;
            y = fminf(y, f->yc) - h * h * k * 0.25f;
        }
        X[q] = x, Y[q] = cm_clamp(y, sole, f->yc);
        L[q] = q ? L[q - 1] + sqrtf((X[q] - X[q - 1]) * (X[q] - X[q - 1]) + (Y[q] - Y[q - 1]) * (Y[q] - Y[q - 1])) : 0.0f;
    }
    float total = L[SH_SAMPLES], band = fminf(0.012f * f->F, 0.3f * total);
    int q = 0;
    for (int j = 0; j <= SH_HALF; ++j) {
        float want = j == 0 ? 0.0f : band + (total - band) * (float)(j - 1) / (float)(SH_HALF - 1);
        if (j == SH_HALF) {
            ox[j] = X[SH_SAMPLES], oy[j] = Y[SH_SAMPLES];
            continue;
        }
        while (q + 1 < SH_SAMPLES && L[q + 1] < want) q++;
        float seg = L[q + 1] - L[q], t = seg > 0 ? cm_saturate((want - L[q]) / seg) : 0.0f;
        ox[j] = X[q] + (X[q + 1] - X[q]) * t, oy[j] = Y[q] + (Y[q + 1] - Y[q]) * t;
    }
}

/* A welt (local x, on the sole; side the sign of its x from the centre)
 * out at least to where the section's hull meets the sole: so the side
 * rises from it without first drawing in. */
static float sh_welt(const ShoeFit *f, float s, float cx, float cy, float w, float side) {
    float dy = cy - f->ys;
    for (int it = 0; it < 4; ++it) {
        float r = fit_R(f, s, cm_atan2(f->ys - cy, w - cx));
        if (!(r > dy)) break;
        float x = cx + side * sqrtf(r * r - dy * dy);
        w = side > 0 ? fmaxf(w, x) : fminf(w, x);
    }
    return w;
}

/* The section's "height" for spreading sections along the foot. */
static float sh_profile(const ShoeFit *f, float s) {
    float cx, cy;
    fit_centre(f, s, &cx, &cy);
    return fit_g(f, s) * (cy - f->ys + fit_R(f, s, 0.5f * KLY_PI));
}

/* Sections i0 .. i1 from s = a to b, evenly by the profile's arc length
 * (the toe's last 2 cm counted up to half as long again: more sections
 * where its cap closes). */
static void sh_spread(const ShoeFit *f, float a, float b, int i0, int i1, float *S) {
    enum { NP = 128 };
    float ps[NP + 1], L[NP + 1];
    float h0 = 0;
    for (int q = 0; q <= NP; ++q) {
        ps[q] = a + (b - a) * (float)q / (float)NP;
        float h = sh_profile(f, ps[q]);
        float wq = 1.0f + (b == f->end ? 0.5f * cm_smoothstep(f->end - 0.02f * f->F, f->end, ps[q]) : 0.0f);
        L[q] = q ? L[q - 1] + wq * sqrtf((ps[q] - ps[q - 1]) * (ps[q] - ps[q - 1]) + (h - h0) * (h - h0)) : 0.0f;
        h0 = h;
    }
    int q = 0;
    for (int i = i0; i <= i1; ++i) {
        float want = L[NP] * (float)(i - i0) / (float)(i1 - i0);
        if (i == i0 || i == i1) {
            S[i] = i == i0 ? a : b;
            continue;
        }
        while (q + 1 < NP && L[q + 1] < want) q++;
        float seg = L[q + 1] - L[q], t = seg > 0 ? cm_saturate((want - L[q]) / seg) : 0.0f;
        S[i] = ps[q] + (ps[q + 1] - ps[q]) * t;
    }
}

static KlyVec3 sh_world(const ShoeFit *f, float s, float x, float y) {
    return kly_v3_add(kly_v3_add(f->heel, kly_v3_scale(f->ax, s)), kly_v3_add(kly_v3_scale(f->lat, x), kly_v3(0, y - f->heel.y, 0)));
}

/* ---- skinning ---- */

typedef struct SkinMix {
    uint16_t j[12];
    float w[12];
    int n;
} SkinMix;

static void mix_add(SkinMix *m, uint16_t j, float w) {
    if (!(w > 0)) return;
    for (int k = 0; k < m->n; ++k)
        if (m->j[k] == j) {
            m->w[k] += w;
            return;
        }
    if (m->n < 12) m->j[m->n] = j, m->w[m->n] = w, m->n++;
}

static void mix_out(SkinMix *m, CharSkinW *out) {
    memset(out, 0, sizeof *out);
    float total = 0;
    for (int k = 0; k < 4; ++k) {
        int best = -1;
        for (int q = 0; q < m->n; ++q)
            if (m->w[q] > 0 && (best < 0 || m->w[q] > m->w[best] || (m->w[q] == m->w[best] && m->j[q] < m->j[best]))) best = q;
        if (best < 0) break;
        out->j[k] = m->j[best], out->w[k] = m->w[best];
        total += m->w[best];
        m->w[best] = -1;
    }
    for (int k = 0; k < 4; ++k) out->w[k] = total > 0 ? out->w[k] / total : (k == 0 ? 1.0f : 0.0f);
}

/* ---- per bake ---- */

static void pts_make(const CharAttach *a, const CharPose *ps, int sd, const KlyVec3 heel, KlyVec3 ax, KlyVec3 lat, ShoePts *pt) {
    const U32Vec *sk = &a->shoe.skin[sd];
    pt->n = sk->len;
    pt->s = kly_alloc(sizeof(float) * (sk->len + 1));
    pt->x = kly_alloc(sizeof(float) * (sk->len + 1));
    pt->y = kly_alloc(sizeof(float) * (sk->len + 1));
    pt->y0 = kly_alloc(sizeof(float) * (sk->len + 1));
    pt->v = sk->data;
    float off = a->shoe.off * ps->scale;
    for (uint32_t i = 0; i < sk->len; ++i) {
        uint32_t v = sk->data[i];
        KlyVec3 q = kly_v3_sub(kly_v3_add(ps->p[v], kly_v3_scale(ps->n[v], off)), heel);
        pt->s[i] = kly_v3_dot(q, ax), pt->x[i] = kly_v3_dot(q, lat), pt->y[i] = q.y + heel.y, pt->y0[i] = ps->p[v].y;
    }
}

static void pts_free(ShoePts *pt) {
    kly_free(pt->s);
    kly_free(pt->x);
    kly_free(pt->y);
    kly_free(pt->y0);
}

/* The values foot sd's fit reads (in: room for 6 per skin vertex and 16
 * more), their count: the shell points' positions and normals, the heel,
 * toe tip, foot and toe joints, the scale, the upper's offset and the
 * foot's length on the template. */
static uint32_t fit_inputs(const CharAttach *a, const CharPose *ps, int sd, float *in) {
    const U32Vec *sk = &a->shoe.skin[sd];
    int lo = sd ? J_LEG_OFFSET : 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < sk->len; ++i) {
        memcpy(in + n, &ps->p[sk->data[i]], sizeof(KlyVec3)), n += 3;
        memcpy(in + n, &ps->n[sk->data[i]], sizeof(KlyVec3)), n += 3;
    }
    memcpy(in + n, &ps->land[sd ? L_HEEL_R : L_HEEL_L], sizeof(KlyVec3)), n += 3;
    memcpy(in + n, &ps->land[sd ? L_TOETIP_R : L_TOETIP_L], sizeof(KlyVec3)), n += 3;
    memcpy(in + n, &ps->joint[J_FOOT_L + lo], sizeof(KlyVec3)), n += 3;
    memcpy(in + n, &ps->joint[J_TOE_L + lo], sizeof(KlyVec3)), n += 3;
    in[n++] = ps->scale, in[n++] = a->shoe.off, in[n++] = a->shoe.len0[sd];
    return n;
}

/* A foot's placing and skinning: the fit f, its sections at S along
 * the foot, its vertices (out) and their skin weights (skin, NULL: none)
 * over the shell points pt, cuff those near the cuff, in order. */
typedef struct FootJob {
    const CharBase *b;
    const ShoeFit *f;
    const ShoePts *pt;
    const uint32_t *cuff;
    uint32_t ncuff;
    int sd;
    float S[SH_N + 1];
    KlyVec3 *out;
    CharSkinW *skin;
} FootJob;

/* Vertex i's skin weights: the foot, the toe past the ball, the leg
 * skin's own weights at the cuff (its nearest shell point's there). */
static void skin_vertex(const FootJob *j, uint32_t i) {
    const CharBase *b = j->b;
    const ShoeFit *f = j->f;
    const ShoePts *pt = j->pt;
    const KlyVec3 *out = j->out;
    int lo = j->sd ? J_LEG_OFFSET : 0;
    uint16_t jf = (uint16_t)(J_FOOT_L + lo), jt = (uint16_t)(J_TOE_L + lo);
    KlyVec3 r = kly_v3_sub(out[i], f->heel);
    float s = kly_v3_dot(r, f->ax), x = kly_v3_dot(r, f->lat), y = out[i].y;
    float wt = cm_smoothstep(f->sball - 0.01f * f->F, f->sball + 0.04f * f->F, s);
    float wl = cm_smoothstep(f->ya, f->yc, y) * (1.0f - wt);
    SkinMix m = { { 0 }, { 0 }, 0 };
    mix_add(&m, jf, (1.0f - wl) * (1.0f - wt));
    mix_add(&m, jt, (1.0f - wl) * wt);
    if (wl > 0) {
        uint32_t best = UINT32_MAX;
        float bd = 1e30f;
        for (uint32_t c = 0; c < j->ncuff; ++c) {
            uint32_t k = j->cuff[c];
            float dd = (pt->s[k] - s) * (pt->s[k] - s) + (pt->x[k] - x) * (pt->x[k] - x);
            if (dd < bd) bd = dd, best = pt->v[k];
        }
        if (best == UINT32_MAX) mix_add(&m, (uint16_t)(J_LEG_L + lo), wl);
        else
            for (int k = 0; k < 4; ++k) mix_add(&m, b->sj[best][k], wl * b->sw[best][k]);
    }
    mix_out(&m, &j->skin[i]);
}

/* Sections begin .. end placed, then their vertices skinned: each
 * section its own. */
static void place_job(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const FootJob *pj = ctx;
    const ShoeFit *f = pj->f;
    KlyVec3 *out = pj->out;
    for (int i = (int)begin; i < (int)end; ++i) {
        float s = pj->S[i], g = fit_g(f, s), cx, cy;
        if (i == 0 || i == SH_N) g = 0.0f;
        fit_centre(f, s, &cx, &cy);
        float wl = tab(f, f->wl, s), wr = tab(f, f->wr, s);
        wl = fminf(wl, cx - 0.004f * f->F), wr = fmaxf(wr, cx + 0.004f * f->F);
        wl = sh_welt(f, s, cx, cy, wl, -1.0f), wr = sh_welt(f, s, cx, cy, wr, 1.0f);
        bool open = i > SH_IB && i < SH_IF;
        float tl = cm_atan2(f->ys - cy, wl - cx) + 2.0f * KLY_PI, tr = cm_atan2(f->ys - cy, wr - cx);
        float el = 0.5f * KLY_PI, er = 0.5f * KLY_PI, dl = 0, dr = 0;
        if (open) {
            float u = (s - f->sc) / f->as, hw = f->ac * sqrtf(fmaxf(1.0f - u * u, 0.0f));
            float xl = f->xc - hw, xr = f->xc + hw;
            el = cm_atan2(f->yc - cy, xl - cx), er = cm_atan2(f->yc - cy, xr - cx);
            dl = sqrtf((xl - cx) * (xl - cx) + (f->yc - cy) * (f->yc - cy)) - fit_R(f, s, el);
            dr = sqrtf((xr - cx) * (xr - cx) + (f->yc - cy) * (f->yc - cy)) - fit_R(f, s, er);
        } else {
            float lift = i <= SH_IB ? f->lift[0] * (1.0f - cm_smoothstep(0.0f, 0.02f * f->F, fit_sb(f) - s))
                                    : f->lift[1] * (1.0f - cm_smoothstep(0.0f, 0.02f * f->F, s - fit_sf(f)));
            dl = dr = lift;
        }
        float lx[SH_HALF + 1], ly[SH_HALF + 1], rx[SH_HALF + 1], ry[SH_HALF + 1];
        sh_side(f, s, g, cx, cy, wl, tl, el, dl, lx, ly);
        sh_side(f, s, g, cx, cy, wr, tr, er, dr, rx, ry);
        uint32_t vs[2 * (SH_HALF + 1) + SH_K + 1], nv = 0;
        for (int j = 0; j <= SH_HALF; ++j) {
            out[vs[nv++] = sh_up(i, j, false)] = sh_world(f, s, lx[j], ly[j]);
            if (j < SH_HALF || open) out[vs[nv++] = sh_up(i, SH_M - j, true)] = sh_world(f, s, rx[j], ry[j]);
        }
        float al = cx + g * (wl - cx), ar = cx + g * (wr - cx);
        float sy = fit_py(f, s) + g * (f->ys - fit_py(f, s));
        for (int k = 0; k <= SH_K; ++k) out[vs[nv++] = sh_sole(i, k)] = sh_world(f, s, cm_lerp(al, ar, (float)k / (float)SH_K), sy);
        if (pj->skin)
            for (uint32_t q = 0; q < nv; ++q) skin_vertex(pj, vs[q]);
    }
}

/* A foot's vertices (j->out: its CHAR_SHOE_NV) over the fit j->f, and
 * their skin weights, its sections split across js's workers (NULL:
 * none). */
static void sh_place(KlyJobSystem *js, FootJob *j) {
    const ShoeFit *f = j->f;
    float *S = j->S;
    sh_spread(f, f->beg, fit_sb(f), 0, SH_IB, S);
    for (int k = 0; k <= SH_NC; ++k) {
        float c = cm_cos(KLY_PI * (float)k / (float)SH_NC);
        S[SH_IB + k] = f->sc - f->as * (0.7f * c + 0.3f * (1.0f - 2.0f * (float)k / (float)SH_NC));
    }
    sh_spread(f, fit_sf(f), f->end, SH_IF, SH_N, S);
    kly_job_parallel_for(js, SH_N + 1, 6, place_job, j);
}

/* Foot sd fitted afresh: its vertices into out (left as they are when
 * the fit can't be made: false), and their skin weights (NULL: none). */
static bool foot_fit(const CharAttach *a, const CharPose *ps, int sd, KlyVec3 *out, CharSkinW *skin) {
    KlyVec3 heel = ps->land[sd ? L_HEEL_R : L_HEEL_L], tip = ps->land[sd ? L_TOETIP_R : L_TOETIP_L];
    KlyVec3 d = kly_v3(tip.x - heel.x, 0, tip.z - heel.z);
    if (!(kly_v3_len2(d) > 1e-8f)) return false;
    KlyVec3 ax = kly_v3_norm(d), lat = kly_v3_cross(kly_v3(0, 1, 0), ax);
    KlyJobSystem *js = ps->shoe ? ps->shoe->jobs : NULL;
    ShoeFit *f = kly_alloc(sizeof(ShoeFit));
    ShoePts pt;
    pts_make(a, ps, sd, heel, ax, lat, &pt);
    bool ok = fit_make(f, js, ps, sd, kly_v3_len(d), a->shoe.len0[sd], heel, ax, lat, &pt);
    if (ok) {
        /* (the shell points near the cuff, for the skin weights there) */
        uint32_t *cuff = kly_alloc(sizeof(uint32_t) * (pt.n + 1)), ncuff = 0;
        for (uint32_t k = 0; k < pt.n; ++k)
            if (!(fabsf(pt.y[k] - f->yc) > 0.015f * f->F)) cuff[ncuff++] = k;
        FootJob j = { ps->base, f, &pt, cuff, ncuff, sd, { 0 }, out, skin };
        sh_place(js, &j);
        kly_free(cuff);
    }
    pts_free(&pt);
    kly_free(f);
    return ok;
}

/* Foot sd: its kept fit when every value it reads is the same, else
 * fitted afresh (and kept, in place of the foot's older one). */
static void foot_eval(const CharAttach *a, const CharPose *ps, int sd, KlyVec3 *out, CharSkinW *skin) {
    CharShoeCache *c = ps->shoe;
    if (!c) {
        foot_fit(a, ps, sd, out, skin);
        return;
    }
    float *in = kly_alloc(sizeof(float) * (6 * a->shoe.skin[sd].len + 16));
    uint32_t nin = fit_inputs(a, ps, sd, in);
    kly_mutex_lock(&c->lock);
    CharShoeFitKept *hit = NULL;
    for (int k = 0; k < 2 && !hit; ++k) {
        CharShoeFitKept *e = &c->kept[sd][k];
        if (e->used && e->nin == nin && !memcmp(e->in, in, sizeof(float) * nin)) hit = e;
    }
    if (hit && (!skin || hit->has_skin)) {
        if (hit->ok) memcpy(out, hit->p, sizeof(KlyVec3) * SH_NV);
        if (hit->ok && skin) memcpy(skin, hit->skin, sizeof(CharSkinW) * SH_NV);
        hit->stamp = ++c->clock;
        kly_mutex_unlock(&c->lock);
        kly_free(in);
        return;
    }
    kly_mutex_unlock(&c->lock);
    bool ok = foot_fit(a, ps, sd, out, skin);
    kly_mutex_lock(&c->lock);
    CharShoeFitKept *e = hit;
    for (int k = 0; k < 2 && !e; ++k)
        if (!c->kept[sd][k].used) e = &c->kept[sd][k];
    if (!e) e = c->kept[sd][0].stamp <= c->kept[sd][1].stamp ? &c->kept[sd][0] : &c->kept[sd][1];
    kly_free(e->in);
    e->in = in, e->nin = nin, e->used = true, e->ok = ok, e->has_skin = ok && skin, e->stamp = ++c->clock;
    if (ok) {
        if (!e->p) e->p = kly_alloc(sizeof(KlyVec3) * SH_NV);
        memcpy(e->p, out, sizeof(KlyVec3) * SH_NV);
    }
    if (e->has_skin) {
        if (!e->skin) e->skin = kly_alloc(sizeof(CharSkinW) * SH_NV);
        memcpy(e->skin, skin, sizeof(CharSkinW) * SH_NV);
    }
    kly_mutex_unlock(&c->lock);
}

typedef struct FeetJob {
    const CharAttach *a;
    const CharPose *ps;
    KlyVec3 *P;
    CharSkinW *skin;
} FeetJob;

static void feet_job(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    KLY_UNUSED(chunk);
    const FeetJob *j = ctx;
    for (uint32_t sd = begin; sd < end; ++sd)
        foot_eval(j->a, j->ps, (int)sd, j->P + (size_t)sd * SH_NV, j->skin ? j->skin + (size_t)sd * SH_NV : NULL);
}

void char_shoe_eval(const CharAttach *a, const CharPose *ps, KlyVec3 *P, CharSkinW *skin) {
    if (a->p.len != 2 * SH_NV) return;
    /* (each foot's fit its own: the same bytes on any number of workers) */
    FeetJob j = { a, ps, P, skin };
    kly_job_parallel_for(ps->shoe ? ps->shoe->jobs : NULL, 2, 1, feet_job, &j);
}

void char_shoe_cache_init(CharShoeCache *c) {
    memset(c, 0, sizeof *c);
    kly_mutex_init(&c->lock);
}

void char_shoe_cache_free(CharShoeCache *c) {
    for (int sd = 0; sd < 2; ++sd)
        for (int k = 0; k < 2; ++k) {
            kly_free(c->kept[sd][k].in);
            kly_free(c->kept[sd][k].p);
            kly_free(c->kept[sd][k].skin);
        }
    kly_mutex_destroy(&c->lock);
    memset(c, 0, sizeof *c);
}

/* ---- the template ---- */

static void push3(U32Vec *t, uint32_t a, uint32_t b, uint32_t c) {
    kly_vec_push(t, a);
    kly_vec_push(t, b);
    kly_vec_push(t, c);
}

/* A quad (q0 q1 q2 q3 round it) into t as (q0 q1 q2) and (q0 q2 q3); a
 * quad with an edge at a pole (pole: 1 q0 = q3, 2 q1 = q2, 3 q0 = q1, 4
 * q2 = q3, both ends one point) the one triangle that isn't. */
static void sh_quad(U32Vec *t, uint32_t base, const uint32_t q[4], int pole) {
    uint32_t a = base + q[0], b = base + q[1], c = base + q[2], d = base + q[3];
    if (pole == 1 || pole == 4) push3(t, a, b, c);
    else if (pole == 2 || pole == 3) push3(t, a, c, d);
    else push3(t, a, b, c), push3(t, a, c, d);
}

/* One foot's triangles at a level of detail (every st-th section, row
 * and column) into t. */
static void sh_tris(uint32_t base, int st, U32Vec *t) {
    for (int i = 0; i < SH_N; i += st) {
        int i2 = i + st, pole = i == 0 ? 1 : i2 == SH_N ? 2 : 0;
        for (int j = 0; j < SH_M; j += st) {
            bool right = j == SH_HALF; /* the quad on the +x side of the top */
            uint32_t q[4] = { sh_up(i, j, right), sh_up(i2, j, right), sh_up(i2, j + st, false), sh_up(i, j + st, false) };
            sh_quad(t, base, q, pole);
        }
        for (int k = 0; k < SH_K; k += st) {
            uint32_t q[4] = { sh_sole(i, k), sh_sole(i, k + st), sh_sole(i2, k + st), sh_sole(i2, k) };
            sh_quad(t, base, q, pole == 1 ? 3 : pole == 2 ? 4 : 0);
        }
    }
}

static float tri_dot(const KlyVec3 *P, uint32_t x, uint32_t y, uint32_t z, KlyVec3 n) {
    KlyVec3 c = kly_v3_cross(kly_v3_sub(P[y], P[x]), kly_v3_sub(P[z], P[x]));
    float l = kly_v3_len(c);
    return l > 0 ? kly_v3_dot(c, n) / l : -1.0f;
}

/* The quads of t (pairs (a b c) (a c d), or (a b d) (b c d) over the
 * other diagonal) each over the diagonal that folds it least at P. */
static void refold(const KlyVec3 *P, uint32_t *t, uint32_t len) {
    for (uint32_t i = 0; i + 5 < len;) {
        uint32_t *u = t + i, *w = t + i + 3, a, b, c, d;
        if (w[0] == u[0] && w[1] == u[2]) a = u[0], b = u[1], c = u[2], d = w[2];
        else if (w[0] == u[1] && w[2] == u[2]) a = u[0], b = u[1], c = w[1], d = u[2];
        else {
            i += 3;
            continue;
        }
        KlyVec3 n = kly_v3_cross(kly_v3_sub(P[c], P[a]), kly_v3_sub(P[d], P[b]));
        float nl = kly_v3_len(n);
        bool other = false;
        if (nl > 0) {
            n = kly_v3_scale(n, 1.0f / nl);
            float m0 = fminf(tri_dot(P, a, b, c, n), tri_dot(P, a, c, d, n)), m1 = fminf(tri_dot(P, a, b, d, n), tri_dot(P, b, c, d, n));
            other = m1 > m0 + 1e-4f;
        }
        if (other) u[0] = a, u[1] = b, u[2] = d, w[0] = b, w[1] = c, w[2] = d;
        else u[0] = a, u[1] = b, u[2] = c, w[0] = a, w[1] = c, w[2] = d;
        i += 6;
    }
}

void char_shoe_refold(CharPart *p) {
    if (p->material != MAT_GARMENT + KLY_CHAR_GARMENT_SHOES || p->p.len != 2 * SH_NV) return;
    refold(p->p.data, p->tri.data, p->tri.len);
    for (int l = 0; l < 2; ++l) refold(p->p.data, p->tri_lod[l].data, p->tri_lod[l].len);
}

void char_shoe_make(const CharBase *b, float off, CharAttach *out) {
    const CharRest *rd = &b->rest0;
    /* the skin it closes round (foot and leg faces reaching below the
     * cuff and a little over it) and the faces it hides (all below it) */
    uint8_t *mark = kly_calloc(b->nv ? b->nv : 1, 1);
    U32Vec cand[2] = { { 0 }, { 0 } };
    for (uint32_t f = 0; f < b->nf; ++f) {
        int part = b->ftag[f].part;
        if ((part != G_FOOT_L && part != G_FOOT_R && part != G_LEG_L && part != G_LEG_R) || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        int sd = part == G_FOOT_R || part == G_LEG_R;
        float cuff = rd->joint[sd ? J_FOOT_R : J_FOOT_L].y + 0.03f;
        float lo = 1e9f, hi = -1e9f;
        for (int k = 0; k < 4; ++k) lo = fminf(lo, b->v0[b->quads[4 * f + k]].y), hi = fmaxf(hi, b->v0[b->quads[4 * f + k]].y);
        if (lo > cuff + 0.025f) continue;
        kly_vec_push(&cand[sd], f);
        for (int k = 0; k < 4; ++k) mark[b->quads[4 * f + k]] |= (uint8_t)(1u << sd);
        if (hi < cuff - 0.012f) kly_vec_push(&out->shoe.hide[sd], f);
    }
    for (uint32_t v = 0; v < b->nv; ++v)
        for (int sd = 0; sd < 2; ++sd)
            if (mark[v] & (1u << sd)) kly_vec_push(&out->shoe.skin[sd], v);
    kly_free(mark);
    out->shoe.off = off;
    for (int sd = 0; sd < 2; ++sd) {
        KlyVec3 h = rd->land[sd ? L_HEEL_R : L_HEEL_L], t = rd->land[sd ? L_TOETIP_R : L_TOETIP_L];
        out->shoe.len0[sd] = kly_v3_len(kly_v3(t.x - h.x, 0, t.z - h.z));
    }
    /* the mesh on the template */
    uint32_t nv = 2 * SH_NV;
    kly_vec_resize(&out->p, nv);
    kly_vec_resize(&out->uv, nv);
    kly_vec_resize(&out->bind, nv);
    kly_vec_resize(&out->weld, nv);
    memset(out->p.data, 0, sizeof(KlyVec3) * nv);
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * (b->nv ? b->nv : 1));
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n);
    CharPose ps = { b, b->v0, n, rd->joint, rd->land, rd->eye_radius, 1.0f };
    /* (a foot the fit can't make: no shoe) */
    for (uint32_t i = 0; i < nv; ++i) out->p.data[i] = kly_v3(1e9f, 0, 0);
    char_shoe_eval(out, &ps, out->p.data, NULL);
    kly_free(n);
    bool ok = true;
    for (uint32_t i = 0; i < nv; ++i) ok = ok && out->p.data[i].x < 1e8f;
    if (!ok) {
        for (int sd = 0; sd < 2; ++sd) kly_vec_free(&cand[sd]);
        attach_free(out);
        return;
    }
    for (int sd = 0; sd < 2; ++sd) {
        uint32_t base = (uint32_t)sd * SH_NV;
        for (uint32_t i = 0; i < SH_NV; ++i) out->weld.data[base + i] = base + i;
        /* UVs: the upper's sides onto the same texels, the sole apart */
        const float *ru = CHAR_UV_SHOE[0], *rs = CHAR_UV_SHOE[1];
        for (int i = 0; i <= SH_N; ++i) {
            float t = (float)i / (float)SH_N;
            for (int j = 0; j <= SH_M; ++j) {
                float r = (float)abs(j - SH_HALF) / (float)SH_HALF;
                KlyVec2 uv = kly_v2(ru[0] + (ru[2] - ru[0]) * r, ru[1] + (ru[3] - ru[1]) * t);
                out->uv.data[base + sh_up(i, j, false)] = uv;
                if (j == SH_HALF) out->uv.data[base + sh_up(i, j, true)] = uv;
            }
            for (int k = 0; k <= SH_K; ++k)
                out->uv.data[base + sh_sole(i, k)] = kly_v2(rs[0] + (rs[2] - rs[0]) * (float)k / (float)SH_K, rs[1] + (rs[3] - rs[1]) * t);
            /* the poles' copies share the first's normal */
            if (i == 0 || i == SH_N) {
                for (int j = 1; j <= SH_M; ++j) out->weld.data[base + sh_up(i, j, false)] = base + sh_up(i, 0, false);
                for (int k = 1; k <= SH_K; ++k) out->weld.data[base + sh_sole(i, k)] = base + sh_sole(i, 0);
            }
        }
        U32Vec full = { 0 };
        sh_tris(base, 1, &full);
        for (uint32_t i = 0; i < full.len; ++i) kly_vec_push(&out->tri, full.data[i]);
        kly_vec_free(&full);
        sh_tris(base, 2, &out->tri_lod[0]);
        sh_tris(base, 4, &out->tri_lod[1]);
    }
    /* each triangle's body face: the nearest of those it closes round
     * (worn clothes over them hide it there) */
    uint32_t nt = out->tri.len / 3;
    kly_vec_resize(&out->tri_face, nt);
    for (uint32_t t = 0; t < nt; ++t) {
        const uint32_t *q = &out->tri.data[3 * t];
        int sd = q[0] >= SH_NV;
        KlyVec3 m = kly_v3_scale(kly_v3_add(kly_v3_add(out->p.data[q[0]], out->p.data[q[1]]), out->p.data[q[2]]), 1.0f / 3.0f);
        uint32_t best = UINT32_MAX;
        float bd = 1e30f;
        for (uint32_t k = 0; k < cand[sd].len; ++k) {
            uint32_t f = cand[sd].data[k];
            KlyVec3 c = kly_v3(0, 0, 0);
            for (int e = 0; e < 4; ++e) c = kly_v3_add(c, b->v0[b->quads[4 * f + e]]);
            float dd = kly_v3_len2(kly_v3_sub(kly_v3_scale(c, 0.25f), m));
            if (dd < bd) bd = dd, best = f;
        }
        out->tri_face.data[t] = best;
    }
    for (int sd = 0; sd < 2; ++sd) kly_vec_free(&cand[sd]);
    /* bound for morphs to the nearest foot or leg triangle that isn't a
     * toe's */
    uint8_t *skip = kly_calloc(b->nf ? b->nf : 1, 1);
    for (uint32_t f = 0; f < b->nf; ++f)
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            for (int c = 0; c < 4; ++c)
                if ((b->sj[v][c] == J_TOE_L || b->sj[v][c] == J_TOE_R) && b->sw[v][c] >= 0.5f) skip[f] = 1;
        }
    for (uint32_t i = 0; i < nv; ++i) {
        CharBind bd = { 0 };
        bd.kind = 1;
        out->bind.data[i] = bd;
    }
    attach_bind_skip(b, out, GB(G_FOOT_L) | GB(G_FOOT_R) | GB(G_LEG_L) | GB(G_LEG_R), skip);
    kly_free(skip);
}

const CharAttach *char_shoe_template(const CharBase *b) {
    CharBase *mb = (CharBase *)(uintptr_t)b;
    CharAttach *t = atomic_load(&mb->shoe);
    if (t) return t->p.len ? t : NULL;
    /* (made here; a bake on another thread asking meanwhile makes the
     * same and keeps whichever was first) */
    CharAttach *made = KLY_NEW(CharAttach);
    made->material = (uint8_t)(MAT_GARMENT + KLY_CHAR_GARMENT_SHOES);
    made->min_gap = CHAR_SHOE_UPPER * 0.35f;
    char_shoe_make(b, CHAR_SHOE_UPPER, made);
    CharAttach *none = NULL;
    if (!atomic_compare_exchange_strong(&mb->shoe, &none, made)) {
        attach_free(made);
        kly_free(made);
        made = none;
    }
    return made->p.len ? made : NULL;
}

void char_shoe_template_free(CharBase *b) {
    CharAttach *t = atomic_exchange(&b->shoe, NULL);
    if (!t) return;
    attach_free(t);
    kly_free(t);
}

/* ---- in the bake ---- */

/* Triangles t (len indices) less those of vertices lo .. hi: the count left. */
static uint32_t drop_foot(uint32_t *t, uint32_t len, uint32_t lo, uint32_t hi) {
    uint32_t n = 0;
    for (uint32_t i = 0; i + 2 < len; i += 3) {
        if (t[i] >= lo && t[i] < hi) continue;
        for (uint32_t k = 0; k < 3; ++k) t[n + k] = t[i + k];
        n += 3;
    }
    return n;
}

unsigned char_shoe_kept(const CharAttach *a, const uint8_t *face_removed) {
    unsigned kept = 0;
    for (int sd = 0; sd < 2; ++sd) {
        const U32Vec *h = &a->shoe.hide[sd];
        bool gone = false;
        for (uint32_t i = 0; i < h->len && !gone; ++i) gone = face_removed[h->data[i]] != 0;
        if (!gone) kept |= 1u << sd;
    }
    return kept;
}

float char_shoe_low(const CharAttach *a, unsigned feet, const KlyVec3 *p) {
    float lo = 1e9f;
    for (int sd = 0; sd < 2; ++sd)
        for (uint32_t i = 0; (feet >> sd & 1) && i < a->shoe.skin[sd].len; ++i) lo = fminf(lo, p[a->shoe.skin[sd].data[i]].y);
    return lo;
}

void char_shoe_feet(const CharAttach *a, const uint8_t *face_removed, CharPart *p, uint8_t *face_drawn) {
    if (!char_shoe_is(a) || p->p.len != 2 * SH_NV) return;
    unsigned kept = char_shoe_kept(a, face_removed);
    for (int sd = 0; sd < 2; ++sd) {
        const U32Vec *h = &a->shoe.hide[sd];
        if (!(kept >> sd & 1)) {
            uint32_t lo = (uint32_t)sd * SH_NV, hi = lo + SH_NV;
            kly_vec_resize(&p->tri, drop_foot(p->tri.data, p->tri.len, lo, hi));
            for (int l = 0; l < 2; ++l) kly_vec_resize(&p->tri_lod[l], drop_foot(p->tri_lod[l].data, p->tri_lod[l].len, lo, hi));
            continue;
        }
        for (uint32_t i = 0; i < h->len; ++i) face_drawn[h->data[i]] = 0;
    }
}
