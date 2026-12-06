/* Face variation sliders (the face_pc_* shape parameters): the principal
 * components of face shape the MakeHuman package's folded macro corners
 * carry and no other face slider covers, one region of the face at a
 * time.
 *
 * Samples: for each gender and age of the package, the three corners
 * mh_build.c folds at an equal mix (macrodetails/<x>-<gender>-<age>), each
 * less their mean, so the mix the base is built on is the samples' mean
 * and nothing of age or gender is left in them.
 *
 * Per region (eyes and lids, nose, mouth and lips, jaw and chin, cheeks,
 * skull): the samples weighted by the region's mask (1 inside, a
 * smoothstep falloff to 0, body and helper vertices only, not the
 * eyeballs, teeth or tongue; mirror symmetric), less what the face sliders already do there: the masked
 * targets of every slider of the face groups (with face fullness and head
 * size), the region's rigid translation and its uniform scale about its
 * centre, all projected out (modified Gram-Schmidt in a fixed order).
 * What is left is decomposed through its Gram matrix (cyclic Jacobi, a
 * fixed number of sweeps); a kept component is the samples combined by
 * its eigenvector, scaled so +-1 is two standard deviations of the
 * samples along it, its largest component positive, made exactly mirror
 * symmetric.
 *
 * Determinism: sums in a fixed order in doubles, sqrt and the four basic
 * operations only (correctly rounded), no unordered iteration. */
#include "mh_build.h"
#include "kly/fs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { FR_EYES, FR_NOSE, FR_MOUTH, FR_JAW, FR_CHEEKS, FR_SKULL, FR_COUNT };

/* The kept components: region, rank (0 = largest), parameter. */
static const struct {
    int region, rank, sp;
} g_pcs[] = {
    { FR_EYES, 0, SP_face_pc_eyes_1 },   { FR_NOSE, 0, SP_face_pc_nose_1 }, { FR_MOUTH, 0, SP_face_pc_mouth_1 },
    { FR_MOUTH, 1, SP_face_pc_mouth_2 }, { FR_JAW, 0, SP_face_pc_jaw_1 },   { FR_JAW, 1, SP_face_pc_jaw_2 },
    { FR_CHEEKS, 0, SP_face_pc_cheeks_1 }, { FR_SKULL, 0, SP_face_pc_skull_1 },
};

#define JACOBI_SWEEPS 40

static double smooth(double e0, double e1, double x) {
    double t = (x - e0) / (e1 - e0);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3.0 - 2.0 * t);
}

/* Normalised ellipsoid distance of p from c (radii r). */
static double ell(const double p[3], const double c[3], const double r[3]) {
    double s = 0;
    for (int k = 0; k < 3; ++k) {
        double d = (p[k] - c[k]) / r[k];
        s += d * d;
    }
    return sqrt(s);
}

static double seg_dist(const double p[3], const double a[3], const double b[3]) {
    double ab[3], ap[3], l2 = 0, t = 0;
    for (int k = 0; k < 3; ++k) ab[k] = b[k] - a[k], ap[k] = p[k] - a[k], l2 += ab[k] * ab[k], t += ap[k] * ab[k];
    t = l2 > 0 ? t / l2 : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double s = 0;
    for (int k = 0; k < 3; ++k) {
        double d = ap[k] - t * ab[k];
        s += d * d;
    }
    return sqrt(s);
}

static void v3d(KlyVec3 v, double o[3]) { o[0] = v.x, o[1] = v.y, o[2] = v.z; }

/* The region's mask at p (|x|: the left side's anchors serve both). */
static double region_mask(int r, const CharBase *b, KlyVec3 pv) {
    double p[3] = { fabs((double)pv.x), pv.y, pv.z };
    double eye[3], tip[3], bridge[3], mouth[3], chin[3], jaw[3], brow[3];
    v3d(b->j0[J_EYE_L], eye);
    eye[0] = fabs(eye[0]);
    v3d(b->l0[L_NOSE_TIP], tip);
    v3d(b->l0[L_NOSE_BRIDGE], bridge);
    v3d(b->l0[L_MOUTH], mouth);
    v3d(b->l0[L_CHIN], chin);
    v3d(b->l0[L_JAW_L], jaw);
    jaw[0] = fabs(jaw[0]);
    v3d(b->l0[L_BROW], brow);
    tip[0] = bridge[0] = mouth[0] = chin[0] = brow[0] = 0;
    switch (r) {
    case FR_EYES: {
        static const double rad[3] = { 0.030, 0.022, 0.030 };
        return 1.0 - smooth(0.6, 1.0, ell(p, eye, rad));
    }
    case FR_NOSE: return 1.0 - smooth(0.012, 0.028, seg_dist(p, bridge, tip));
    case FR_MOUTH: {
        static const double rad[3] = { 0.040, 0.022, 0.030 };
        return 1.0 - smooth(0.6, 1.0, ell(p, mouth, rad));
    }
    case FR_JAW: return 1.0 - smooth(0.015, 0.050, seg_dist(p, jaw, chin));
    case FR_CHEEKS: {
        static const double rad[3] = { 0.028, 0.028, 0.030 };
        double c[3] = { eye[0] + 0.008, 0.5 * (eye[1] + mouth[1]), eye[2] - 0.005 };
        return 1.0 - smooth(0.6, 1.0, ell(p, c, rad));
    }
    case FR_SKULL: {
        double top = smooth(brow[1] + 0.005, brow[1] + 0.03, p[1]);
        double back = smooth(jaw[2] - 0.02, jaw[2] - 0.045, p[2]) * smooth(jaw[1], jaw[1] + 0.02, p[1]);
        double m = top > back ? top : back;
        return m * smooth(chin[1] - 0.03, chin[1], p[1]) * (1.0 - smooth(0.10, 0.13, p[0]));
    }
    default: return 0;
    }
}

static double dot(const double *a, const double *b, uint32_t n) {
    double s = 0;
    for (uint32_t i = 0; i < n; ++i) s += a[i] * b[i];
    return s;
}

/* x -= (x . q) q for each unit q in order. */
static void project_out(double *x, const double *q, uint32_t nq, uint32_t n) {
    for (uint32_t k = 0; k < nq; ++k) {
        const double *qk = q + (size_t)k * n;
        double d = dot(x, qk, n);
        for (uint32_t i = 0; i < n; ++i) x[i] -= d * qk[i];
    }
}

/* Appends v (normalised) to the orthonormal set q when something of it is
 * left after the set (relative to its own length). */
static uint32_t gs_add(double *q, uint32_t nq, double *v, uint32_t n) {
    double l0 = dot(v, v, n);
    if (!(l0 > 0)) return nq;
    project_out(v, q, nq, n);
    project_out(v, q, nq, n); /* twice: the set stays orthonormal to rounding */
    double l = dot(v, v, n);
    if (!(l > 1e-10 * l0)) return nq;
    double inv = 1.0 / sqrt(l);
    double *dst = q + (size_t)nq * n;
    for (uint32_t i = 0; i < n; ++i) dst[i] = v[i] * inv;
    return nq + 1;
}

/* Eigen-decomposition of the symmetric m x m matrix a (destroyed): its
 * eigenvalues in w, eigenvectors as the columns of v (v[i * m + k]). */
static void jacobi(double *a, uint32_t m, double *w, double *v) {
    for (uint32_t i = 0; i < m; ++i)
        for (uint32_t k = 0; k < m; ++k) v[i * m + k] = i == k ? 1.0 : 0.0;
    for (int sweep = 0; sweep < JACOBI_SWEEPS; ++sweep)
        for (uint32_t p = 0; p < m; ++p)
            for (uint32_t q = p + 1; q < m; ++q) {
                double apq = a[p * m + q];
                if (apq == 0) continue;
                double th = (a[q * m + q] - a[p * m + p]) / (2.0 * apq);
                double t = (th >= 0 ? 1.0 : -1.0) / (fabs(th) + sqrt(th * th + 1.0));
                double c = 1.0 / sqrt(t * t + 1.0), s = t * c;
                for (uint32_t k = 0; k < m; ++k) {
                    double akp = a[k * m + p], akq = a[k * m + q];
                    a[k * m + p] = c * akp - s * akq;
                    a[k * m + q] = s * akp + c * akq;
                }
                for (uint32_t k = 0; k < m; ++k) {
                    double apk = a[p * m + k], aqk = a[q * m + k];
                    a[p * m + k] = c * apk - s * aqk;
                    a[q * m + k] = s * apk + c * aqk;
                }
                for (uint32_t k = 0; k < m; ++k) {
                    double vkp = v[k * m + p], vkq = v[k * m + q];
                    v[k * m + p] = c * vkp - s * vkq;
                    v[k * m + q] = s * vkp + c * vkq;
                }
            }
    for (uint32_t i = 0; i < m; ++i) w[i] = a[i * m + i];
}

/* A target file summed densely into out (3 * no, original numbering). */
static bool read_dense(const MhStage *s, const char *rel, double factor, double *out) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, s->data, "targets");
    KlyStrBuf q = { 0 };
    kly_path_join(&q, kly_sb_cstr(&p), rel);
    MhTarget t;
    bool ok = mh_target_read(kly_sb_cstr(&q), s->no, &t, s->hash);
    kly_sb_free(&p);
    kly_sb_free(&q);
    if (!ok) {
        snprintf(s->err, s->errn, "cannot read target %s", rel);
        return false;
    }
    for (uint32_t i = 0; i < t.n; ++i) {
        double *a = &out[3 * (size_t)t.idx[i]];
        a[0] += factor * t.d[i].x, a[1] += factor * t.d[i].y, a[2] += factor * t.d[i].z;
    }
    mh_target_free(&t);
    return true;
}

static bool face_param(int sp) {
    if (sp < 0 || sp >= SP_SHAPE_COUNT) return false;
    if (sp == SP_fat_face || sp == SP_head_size) return true;
    int g = kly_char_param_info((uint32_t)sp)->group;
    return g >= KLY_CHAR_GROUP_FACE && g <= KLY_CHAR_GROUP_CHEEKS;
}

/* The eyeballs, teeth and tongue keep their shape (they follow the face
 * as placed parts); the eyelashes, hair and garment helpers follow it. */
static bool rigid_helper(const MhObj *o, uint32_t v) {
    static const char *const rigid[] = { "helper-l-eye", "helper-r-eye", "helper-upper-teeth", "helper-lower-teeth", "helper-tongue" };
    int32_t g = o->vgroup[v];
    if (g < 0 || (uint32_t)g >= o->ngroups) return false;
    for (size_t i = 0; i < sizeof rigid / sizeof rigid[0]; ++i)
        if (!strcmp(o->gname[g], rigid[i])) return true;
    return false;
}

bool mh_face_pcs(const MhStage *s) {
    const CharBase *b = s->b;
    uint32_t no = s->no;
    bool ok = true;
    /* the vertices any region reaches (body and helpers), compact */
    double *mask = kly_calloc((size_t)FR_COUNT * no, sizeof(double));
    U32Vec vs = { 0 };
    for (uint32_t v = 0; v < no; ++v) {
        if (s->map[v] < 0 || rigid_helper(s->obj, v)) continue;
        bool any = false;
        for (int r = 0; r < FR_COUNT; ++r) {
            double m = region_mask(r, b, s->pos[v]);
            mask[(size_t)r * no + v] = m;
            any = any || m > 0;
        }
        if (any) kly_vec_push(&vs, v);
    }
    uint32_t nv = vs.len, n = 3 * nv;
    /* the samples: per gender and age, the folded corners less their mean */
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, s->data, "targets/macrodetails");
    KlyPathList names = { 0 };
    if (!kly_fs_list(kly_sb_cstr(&dir), &names)) {
        snprintf(s->err, s->errn, "cannot list targets/macrodetails");
        ok = false;
    }
    kly_sb_free(&dir);
    KlyVec(double *) samples = { 0 };
    double *dense[3] = { kly_alloc(sizeof(double) * 3 * no), kly_alloc(sizeof(double) * 3 * no), kly_alloc(sizeof(double) * 3 * no) };
    for (int g = 0; g < 2 && ok; ++g)
        for (int a = 0; a < 4 && ok; ++a) {
            char suffix[48], rel[160];
            snprintf(suffix, sizeof suffix, "-%s-%s.target", mh_gender_name(g), mh_age_name(a));
            size_t sl = strlen(suffix);
            int found = 0;
            for (uint32_t i = 0; i < names.len && ok; ++i) {
                const char *nm = names.data[i];
                size_t nl = strlen(nm);
                if (nl <= sl || strcmp(nm + nl - sl, suffix) != 0 || memchr(nm, '-', nl - sl) || strncmp(nm, "universal", 9) == 0)
                    continue;
                if (found == 3) {
                    snprintf(s->err, s->errn, "macrodetails: more than 3 folded corners");
                    ok = false;
                    break;
                }
                memset(dense[found], 0, sizeof(double) * 3 * no);
                snprintf(rel, sizeof rel, "macrodetails/%s", nm);
                ok = read_dense(s, rel, 1.0, dense[found]);
                found++;
            }
            if (ok && found != 3) {
                snprintf(s->err, s->errn, "macrodetails: %d folded corners for %s %s (expected 3)", found, mh_gender_name(g), mh_age_name(a));
                ok = false;
            }
            for (int k = 0; k < 3 && ok; ++k) {
                double *x = kly_alloc(sizeof(double) * (n ? n : 1));
                for (uint32_t i = 0; i < nv; ++i)
                    for (int c = 0; c < 3; ++c) {
                        size_t o = 3 * (size_t)vs.data[i] + (size_t)c;
                        double mean = (dense[0][o] + dense[1][o] + dense[2][o]) / 3.0;
                        x[3 * i + (uint32_t)c] = dense[k][o] - mean;
                    }
                kly_vec_push(&samples, x);
            }
        }
    kly_fs_list_free(&names);
    /* the face sliders' targets (each file of each end) */
    KlyVec(double *) basis = { 0 };
    for (uint32_t i = 0; ok && i < mh_slider_count(); ++i) {
        int sp, side;
        const char *path;
        float f;
        mh_slider_row(i, &sp, &side, &path, &f);
        if (!face_param(sp)) continue;
        char rel[200];
        snprintf(rel, sizeof rel, "%s.target", path);
        memset(dense[0], 0, sizeof(double) * 3 * no);
        ok = read_dense(s, rel, 1.0, dense[0]);
        double *x = kly_alloc(sizeof(double) * (n ? n : 1));
        for (uint32_t k = 0; k < nv; ++k)
            for (int c = 0; c < 3; ++c) x[3 * k + (uint32_t)c] = dense[0][3 * (size_t)vs.data[k] + (size_t)c];
        kly_vec_push(&basis, x);
    }
    uint32_t ns = samples.len, nb = basis.len;
    if (ok && ns < 4) {
        snprintf(s->err, s->errn, "face variation: %u samples", ns);
        ok = false;
    }
    /* per region */
    double *q = kly_alloc(sizeof(double) * (size_t)(nb + 4) * (n ? n : 1));
    double *X = kly_alloc(sizeof(double) * (size_t)(ns ? ns : 1) * (n ? n : 1));
    double *tmp = kly_alloc(sizeof(double) * (n ? n : 1));
    double *G = kly_alloc(sizeof(double) * (size_t)(ns ? ns : 1) * (ns ? ns : 1));
    double *V = kly_alloc(sizeof(double) * (size_t)(ns ? ns : 1) * (ns ? ns : 1));
    double *w = kly_alloc(sizeof(double) * (ns ? ns : 1));
    double *comp = kly_alloc(sizeof(double) * (n ? n : 1));
    for (int r = 0; ok && r < FR_COUNT; ++r) {
        const double *m = mask + (size_t)r * no;
        uint32_t nq = 0;
        for (uint32_t k = 0; k < nb; ++k) {
            for (uint32_t i = 0; i < nv; ++i)
                for (int c = 0; c < 3; ++c) tmp[3 * i + (uint32_t)c] = basis.data[k][3 * i + (uint32_t)c] * m[vs.data[i]];
            nq = gs_add(q, nq, tmp, n);
        }
        /* the rigid translation and the uniform scale about the centre */
        double cen[3] = { 0, 0, 0 }, mw = 0;
        for (uint32_t i = 0; i < nv; ++i) {
            double mi = m[vs.data[i]];
            KlyVec3 p = s->pos[vs.data[i]];
            cen[0] += mi * p.x, cen[1] += mi * p.y, cen[2] += mi * p.z, mw += mi;
        }
        for (int c = 0; c < 3; ++c) cen[c] = mw > 0 ? cen[c] / mw : 0;
        for (int ax = 0; ax < 4; ++ax) {
            for (uint32_t i = 0; i < nv; ++i) {
                double mi = m[vs.data[i]];
                KlyVec3 p = s->pos[vs.data[i]];
                double d[3] = { p.x - cen[0], p.y - cen[1], p.z - cen[2] };
                for (int c = 0; c < 3; ++c) tmp[3 * i + (uint32_t)c] = ax < 3 ? (c == ax ? mi : 0.0) : mi * d[c];
            }
            nq = gs_add(q, nq, tmp, n);
        }
        /* the masked samples less those */
        for (uint32_t k = 0; k < ns; ++k) {
            double *x = X + (size_t)k * n;
            for (uint32_t i = 0; i < nv; ++i)
                for (int c = 0; c < 3; ++c) x[3 * i + (uint32_t)c] = samples.data[k][3 * i + (uint32_t)c] * m[vs.data[i]];
            project_out(x, q, nq, n);
        }
        for (uint32_t i = 0; i < ns; ++i)
            for (uint32_t k = i; k < ns; ++k) G[i * ns + k] = G[k * ns + i] = dot(X + (size_t)i * n, X + (size_t)k * n, n);
        jacobi(G, ns, w, V);
        /* eigenvalues in descending order (ties: the lower index first) */
        uint32_t order[64];
        uint32_t no_ = ns < 64 ? ns : 64;
        for (uint32_t i = 0; i < no_; ++i) order[i] = i;
        for (uint32_t i = 0; i < no_; ++i)
            for (uint32_t k = i + 1; k < no_; ++k)
                if (w[order[k]] > w[order[i]]) {
                    uint32_t t = order[i];
                    order[i] = order[k], order[k] = t;
                }
        for (size_t pi = 0; ok && pi < sizeof g_pcs / sizeof g_pcs[0]; ++pi) {
            if (g_pcs[pi].region != r) continue;
            uint32_t e = order[g_pcs[pi].rank];
            if (!(w[e] > 0)) {
                snprintf(s->err, s->errn, "face variation: region %d has no component %d", r, g_pcs[pi].rank + 1);
                ok = false;
                break;
            }
            /* sum_k v_ke x_k / sqrt(w) is the unit component; the samples'
             * deviation along it is sqrt(w / ns), and +1 is two of those */
            double f = 2.0 / sqrt((double)ns);
            memset(comp, 0, sizeof(double) * n);
            for (uint32_t k = 0; k < ns; ++k) {
                double c = V[k * ns + e] * f;
                const double *x = X + (size_t)k * n;
                for (uint32_t i = 0; i < n; ++i) comp[i] += c * x[i];
            }
            uint32_t big = 0;
            for (uint32_t i = 1; i < n; ++i)
                if (fabs(comp[i]) > fabs(comp[big])) big = i;
            double sg = comp[big] < 0 ? -1.0 : 1.0;
            /* mirror symmetric: a left vertex's delta and its mirror's,
             * averaged and copied mirrored; the mid-plane keeps x = 0 */
            memset(s->acc, 0, sizeof(double) * 3 * no);
            for (uint32_t i = 0; i < nv; ++i)
                for (int c = 0; c < 3; ++c) s->acc[3 * (size_t)vs.data[i] + (size_t)c] = sg * comp[3 * i + (uint32_t)c];
            for (uint32_t i = 0; i < nv; ++i) {
                uint32_t v = vs.data[i], mv = s->omirror[v];
                KlyVec3 p = s->pos[v];
                double *a = &s->acc[3 * (size_t)v];
                if (p.x == 0) {
                    a[0] = 0;
                    continue;
                }
                if (p.x < 0 || mv == UINT32_MAX) continue;
                double *am = &s->acc[3 * (size_t)mv];
                double x = 0.5 * (a[0] - am[0]), y = 0.5 * (a[1] + am[1]), z = 0.5 * (a[2] + am[2]);
                a[0] = x, a[1] = y, a[2] = z;
                am[0] = -x, am[1] = y, am[2] = z;
            }
            int sp = g_pcs[pi].sp;
            char name[48];
            float lo, hi;
            char_shape_param_range(sp, &lo, &hi);
            snprintf(name, sizeof name, "%s+", char_shape_param_id(sp));
            s->emit_param(s->ctx, name, sp, 1, hi);
            for (size_t i = 0; i < 3 * (size_t)no; ++i) s->acc[i] = -s->acc[i];
            snprintf(name, sizeof name, "%s-", char_shape_param_id(sp));
            s->emit_param(s->ctx, name, sp, -1, lo);
        }
    }
    kly_free(q);
    kly_free(X);
    kly_free(tmp);
    kly_free(G);
    kly_free(V);
    kly_free(w);
    kly_free(comp);
    for (uint32_t i = 0; i < samples.len; ++i) kly_free(samples.data[i]);
    for (uint32_t i = 0; i < basis.len; ++i) kly_free(basis.data[i]);
    kly_vec_free(&samples);
    kly_vec_free(&basis);
    for (int k = 0; k < 3; ++k) kly_free(dense[k]);
    kly_vec_free(&vs);
    kly_free(mask);
    return ok;
}
