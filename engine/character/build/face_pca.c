/* Face variation sliders (midface_projection, face_breadth,
 * feature_width): the principal components of head and face shape in the
 * MakeHuman package's folded macro corners, largest first.
 *
 * Samples: for each gender and age of the package, the three corners
 * mh_build.c folds at an equal mix (macrodetails/<x>-<gender>-<age>), each
 * less their mean, so the mix the base is built on is the samples' mean
 * and nothing of age or gender is left in them.
 *
 * Each sample is low-passed first: SMOOTH_ITERS rounds of uniform
 * Laplacian smoothing of its delta field over the mesh's edges (body and
 * helpers, not the eyeballs, teeth or tongue: they follow rigidly below),
 * so the components see shape rather than per-vertex sculpting. Then the
 * head's rigid translation and uniform scale (weighted by the head's
 * falloff) are taken out: body proportions move and size the head, which
 * the stature and the head size slider already do.
 *
 * The components come from the samples' Gram matrix in the inner product
 * weighted by the head's falloff (1 above the chin, a smoothstep to 0 down
 * the neck), by cyclic Jacobi with a fixed number of sweeps. A component
 * is the samples combined by its eigenvector, +1 being two standard
 * deviations of the samples along it, its sign fixed by its geometric
 * reference (mh_face_pc_ref: +1 moves the reference region's mean the
 * named way, by at least REF_MIN, or the import fails, so a package
 * update can't flip a slider); the falloff is applied to it afterwards
 * (C1, no cut), and it is made exactly mirror symmetric. The eyeballs, teeth, tongue and the joint cubes move
 * rigidly with the face around them (the mean delta within RIGID_REACH of
 * their centre), so the eyes, mouth parts and joints follow.
 *
 * Checks: a component that mostly duplicates a face slider (the cosine
 * with one of its ends above DUP_COS in the weighted metric) is passed
 * over for the next; and each kept component at +1 may bend the surface
 * no more than the nose sliders do (the largest change of the dot product
 * of two adjacent faces' normals over the head, against the lower median
 * of the nose slider ends'), or the import fails.
 *
 * Determinism: sums in a fixed order in doubles, sqrt and the four basic
 * operations only (correctly rounded), sorts on total orders, no
 * unordered iteration. */
#include "mh_build.h"
#include "kly/fs.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int g_pcs[] = { SP_midface_projection, SP_face_breadth, SP_feature_width };
#define PC_COUNT ((int)(sizeof g_pcs / sizeof g_pcs[0]))

#define SMOOTH_ITERS 100
#define SMOOTH_LAMBDA 0.5
#define JACOBI_SWEEPS 40
#define DUP_COS 0.7
#define RIGID_REACH 0.03
#define REF_MIN 0.0001 /* metres */

uint32_t mh_face_pc_count(void) { return (uint32_t)PC_COUNT; }

int mh_face_pc_param(uint32_t i) { return i < (uint32_t)PC_COUNT ? g_pcs[i] : -1; }

/* The references, from the base's landmarks (rest, metres):
 *  - midface_projection, +Z: the subnasale, the skin within 2 cm of the
 *    midpoint of the nose tip and the mouth;
 *  - face_breadth, +X: the left cheek and jaw, the skin outward of 60% of
 *    the jaw angle's width, between the chin's and the brow's heights and
 *    in front of the ear's centre;
 *  - feature_width, +X: the left nose wing (alar), the skin within 1 cm of
 *    the point at 60% of the mouth corner's width, the nose tip's height
 *    and halfway between the nose tip's and the mouth corner's depths. */
int mh_face_pc_ref(uint32_t i, const KlyVec3 *land, KlyVec3 p) {
    KlyVec3 tip = land[L_NOSE_TIP], m = land[L_MOUTH], ml = land[L_MOUTH_L];
    if (i == 0) {
        KlyVec3 c = kly_v3((tip.x + m.x) * 0.5f, (tip.y + m.y) * 0.5f, (tip.z + m.z) * 0.5f);
        return kly_v3_len2(kly_v3_sub(p, c)) < 0.02f * 0.02f ? 2 : -1;
    }
    if (i == 1)
        return p.x > 0.6f * land[L_JAW_L].x && p.y > land[L_CHIN].y && p.y < land[L_BROW].y && p.z > land[L_EAR_L].z ? 0 : -1;
    if (i == 2) {
        KlyVec3 c = kly_v3(0.6f * ml.x, tip.y, (tip.z + ml.z) * 0.5f);
        return kly_v3_len2(kly_v3_sub(p, c)) < 0.01f * 0.01f ? 0 : -1;
    }
    return -1;
}

static double smooth(double e0, double e1, double x) {
    double t = (x - e0) / (e1 - e0);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3.0 - 2.0 * t);
}

/* The eyeballs, teeth and tongue: rigid, never smoothed with the skin. */
static bool rigid_group(const char *g) {
    static const char *const rigid[] = { "helper-l-eye", "helper-r-eye", "helper-upper-teeth", "helper-lower-teeth", "helper-tongue" };
    for (size_t i = 0; i < sizeof rigid / sizeof rigid[0]; ++i)
        if (!strcmp(g, rigid[i])) return true;
    return false;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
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

typedef struct EdgeFace {
    uint64_t edge;
    uint32_t face;
} EdgeFace;

static int cmp_edge_face(const void *a, const void *b) {
    const EdgeFace *x = a, *y = b;
    if (x->edge != y->edge) return x->edge < y->edge ? -1 : 1;
    return x->face < y->face ? -1 : x->face > y->face;
}

typedef struct Mesh {
    uint32_t no;
    uint8_t *ok;             /* smoothed with the skin */
    uint32_t *nb_start, *nb; /* neighbours over the edges between ok vertices */
    /* adjacent body faces over the head: pairs of face indices */
    uint32_t npairs;
    uint32_t *pairs;
} Mesh;

/* The face's normal at positions p + d (d may be NULL): Newell's sum. */
static void face_normal(const MhObj *o, uint32_t f, const KlyVec3 *p, const double *d, double n[3]) {
    uint32_t a = o->fstart.data[f], e = o->fstart.data[f + 1];
    n[0] = n[1] = n[2] = 0;
    for (uint32_t i = a; i < e; ++i) {
        uint32_t u = o->fv.data[i], v = o->fv.data[i + 1 < e ? i + 1 : a];
        double pu[3] = { p[u].x, p[u].y, p[u].z }, pv[3] = { p[v].x, p[v].y, p[v].z };
        if (d)
            for (int k = 0; k < 3; ++k) pu[k] += d[3 * (size_t)u + (size_t)k], pv[k] += d[3 * (size_t)v + (size_t)k];
        n[0] += (pu[1] - pv[1]) * (pu[2] + pv[2]);
        n[1] += (pu[2] - pv[2]) * (pu[0] + pv[0]);
        n[2] += (pu[0] - pv[0]) * (pu[1] + pv[1]);
    }
    double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l > 0) n[0] /= l, n[1] /= l, n[2] /= l;
}

/* The largest change of the adjacent faces' normals' dot product under d. */
static double bend(const MhStage *s, const Mesh *m, const double *d) {
    double worst = 0;
    for (uint32_t i = 0; i < m->npairs; ++i) {
        double a0[3], b0[3], a1[3], b1[3];
        face_normal(s->obj, m->pairs[2 * i], s->pos, NULL, a0);
        face_normal(s->obj, m->pairs[2 * i + 1], s->pos, NULL, b0);
        face_normal(s->obj, m->pairs[2 * i], s->pos, d, a1);
        face_normal(s->obj, m->pairs[2 * i + 1], s->pos, d, b1);
        double c = fabs((a1[0] * b1[0] + a1[1] * b1[1] + a1[2] * b1[2]) - (a0[0] * b0[0] + a0[1] * b0[1] + a0[2] * b0[2]));
        if (c > worst) worst = c;
    }
    return worst;
}

static void mesh_build(const MhStage *s, const double *w, Mesh *m) {
    const MhObj *o = s->obj;
    uint32_t no = s->no;
    m->no = no;
    m->ok = kly_calloc(no ? no : 1, 1);
    for (uint32_t v = 0; v < no; ++v) {
        int32_t g = o->vgroup[v];
        m->ok[v] = s->map[v] >= 0 && !(g >= 0 && (uint32_t)g < o->ngroups && rigid_group(o->gname[g]));
    }
    /* edges (lower index first), sorted and unique */
    KlyVec(uint64_t) e = { 0 };
    uint32_t nf = mh_obj_face_count(o);
    for (uint32_t f = 0; f < nf; ++f) {
        uint32_t a = o->fstart.data[f], b = o->fstart.data[f + 1];
        for (uint32_t i = a; i < b; ++i) {
            uint32_t u = o->fv.data[i], v = o->fv.data[i + 1 < b ? i + 1 : a];
            if (u == v || !m->ok[u] || !m->ok[v]) continue;
            uint32_t lo = u < v ? u : v, hi = u < v ? v : u;
            kly_vec_push(&e, ((uint64_t)lo << 32) | hi);
        }
    }
    if (e.len) qsort(e.data, e.len, sizeof(uint64_t), cmp_u64);
    uint32_t ne = 0;
    for (uint32_t i = 0; i < e.len; ++i)
        if (!ne || e.data[i] != e.data[ne - 1]) e.data[ne++] = e.data[i];
    m->nb_start = kly_calloc((size_t)no + 1, sizeof(uint32_t));
    for (uint32_t i = 0; i < ne; ++i) m->nb_start[(uint32_t)(e.data[i] >> 32) + 1]++, m->nb_start[(uint32_t)e.data[i] + 1]++;
    for (uint32_t v = 0; v < no; ++v) m->nb_start[v + 1] += m->nb_start[v];
    m->nb = kly_alloc(sizeof(uint32_t) * (2 * (size_t)ne + 1));
    uint32_t *fill = kly_alloc(sizeof(uint32_t) * (no ? no : 1));
    memcpy(fill, m->nb_start, sizeof(uint32_t) * no);
    for (uint32_t i = 0; i < ne; ++i) {
        uint32_t lo = (uint32_t)(e.data[i] >> 32), hi = (uint32_t)e.data[i];
        m->nb[fill[lo]++] = hi;
        m->nb[fill[hi]++] = lo;
    }
    kly_free(fill);
    kly_vec_free(&e);
    /* body faces wholly in the head: each edge's faces, sorted by edge
     * then face; an edge with exactly two gives a pair */
    int32_t body = mh_obj_group(o, "body");
    KlyVec(EdgeFace) ef = { 0 };
    for (uint32_t f = 0; f < nf; ++f) {
        if (o->fgroup.data[f] != (uint16_t)body) continue;
        uint32_t a = o->fstart.data[f], b = o->fstart.data[f + 1];
        bool in = true;
        for (uint32_t i = a; i < b && in; ++i) in = w[o->fv.data[i]] > 0;
        if (!in) continue;
        for (uint32_t i = a; i < b; ++i) {
            uint32_t u = o->fv.data[i], v = o->fv.data[i + 1 < b ? i + 1 : a];
            uint32_t lo = u < v ? u : v, hi = u < v ? v : u;
            EdgeFace x = { ((uint64_t)lo << 32) | hi, f };
            kly_vec_push(&ef, x);
        }
    }
    if (ef.len) qsort(ef.data, ef.len, sizeof(EdgeFace), cmp_edge_face);
    uint32_t n = ef.len;
    const EdgeFace *rec = ef.data;
    U32Vec pairs = { 0 };
    for (uint32_t i = 0; i < n;) {
        uint32_t j = i;
        while (j < n && rec[j].edge == rec[i].edge) ++j;
        if (j - i == 2) {
            kly_vec_push(&pairs, rec[i].face);
            kly_vec_push(&pairs, rec[i + 1].face);
        }
        i = j;
    }
    m->npairs = pairs.len / 2;
    m->pairs = pairs.data;
    kly_vec_free(&ef);
}

static void mesh_free(Mesh *m) {
    kly_free(m->ok);
    kly_free(m->nb_start);
    kly_free(m->nb);
    kly_free(m->pairs);
}

/* SMOOTH_ITERS rounds of uniform Laplacian smoothing of d over the ok
 * vertices (others keep theirs). */
static void low_pass(const Mesh *m, double *d, double *tmp) {
    size_t n3 = 3 * (size_t)m->no;
    for (int it = 0; it < SMOOTH_ITERS; ++it) {
        memcpy(tmp, d, sizeof(double) * n3);
        for (uint32_t v = 0; v < m->no; ++v) {
            uint32_t a = m->nb_start[v], b = m->nb_start[v + 1];
            if (!m->ok[v] || a == b) continue;
            double sum[3] = { 0, 0, 0 };
            for (uint32_t i = a; i < b; ++i)
                for (int k = 0; k < 3; ++k) sum[k] += tmp[3 * (size_t)m->nb[i] + (size_t)k];
            for (int k = 0; k < 3; ++k) {
                double avg = sum[k] / (double)(b - a), x = tmp[3 * (size_t)v + (size_t)k];
                d[3 * (size_t)v + (size_t)k] = x + SMOOTH_LAMBDA * (avg - x);
            }
        }
    }
}

bool mh_face_pcs(const MhStage *s) {
    const CharBase *b = s->b;
    const MhObj *o = s->obj;
    uint32_t no = s->no;
    size_t n3 = 3 * (size_t)no;
    bool ok = true;
    /* the head's falloff: 1 from 1 cm under the chin up, 0 from 6 cm under it down */
    double chin_y = b->l0[L_CHIN].y;
    double *w = kly_calloc(no ? no : 1, sizeof(double));
    for (uint32_t v = 0; v < no; ++v) w[v] = s->map[v] >= 0 ? smooth(chin_y - 0.06, chin_y - 0.01, s->pos[v].y) : 0.0;
    Mesh mesh = { 0 };
    mesh_build(s, w, &mesh);
    int32_t body = mh_obj_group(o, "body");
    for (uint32_t v = 0; v < no; ++v)
        if (!mesh.ok[v]) w[v] = 0;
    double wsum = 0, hc[3] = { 0, 0, 0 };
    for (uint32_t v = 0; v < no; ++v) wsum += w[v], hc[0] += w[v] * s->pos[v].x, hc[1] += w[v] * s->pos[v].y, hc[2] += w[v] * s->pos[v].z;
    for (int k = 0; k < 3; ++k) hc[k] = wsum > 0 ? hc[k] / wsum : 0;
    double r2 = 0;
    for (uint32_t v = 0; v < no; ++v) {
        double r[3] = { s->pos[v].x - hc[0], s->pos[v].y - hc[1], s->pos[v].z - hc[2] };
        r2 += w[v] * (r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    }
    /* the samples */
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, s->data, "targets/macrodetails");
    KlyPathList names = { 0 };
    if (!kly_fs_list(kly_sb_cstr(&dir), &names)) {
        snprintf(s->err, s->errn, "cannot list targets/macrodetails");
        ok = false;
    }
    kly_sb_free(&dir);
    KlyVec(double *) samples = { 0 };
    double *dense[3] = { kly_alloc(sizeof(double) * n3), kly_alloc(sizeof(double) * n3), kly_alloc(sizeof(double) * n3) };
    double *tmp = kly_alloc(sizeof(double) * n3);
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
                memset(dense[found], 0, sizeof(double) * n3);
                snprintf(rel, sizeof rel, "macrodetails/%s", nm);
                ok = read_dense(s, rel, 1.0, dense[found]);
                found++;
            }
            if (ok && found != 3) {
                snprintf(s->err, s->errn, "macrodetails: %d folded corners for %s %s (expected 3)", found, mh_gender_name(g), mh_age_name(a));
                ok = false;
            }
            for (int k = 0; k < 3 && ok; ++k) {
                double *x = kly_alloc(sizeof(double) * n3);
                for (size_t i = 0; i < n3; ++i) x[i] = mesh.ok[i / 3] ? dense[k][i] - (dense[0][i] + dense[1][i] + dense[2][i]) / 3.0 : 0.0;
                low_pass(&mesh, x, tmp);
                /* less the head's translation and uniform scale */
                double t[3] = { 0, 0, 0 }, sc = 0;
                for (uint32_t v = 0; v < no; ++v)
                    for (int c = 0; c < 3; ++c) t[c] += w[v] * x[3 * (size_t)v + (size_t)c];
                for (int c = 0; c < 3; ++c) t[c] = wsum > 0 ? t[c] / wsum : 0;
                for (uint32_t v = 0; v < no; ++v) {
                    if (!mesh.ok[v]) continue;
                    for (int c = 0; c < 3; ++c) x[3 * (size_t)v + (size_t)c] -= t[c];
                    double r[3] = { s->pos[v].x - hc[0], s->pos[v].y - hc[1], s->pos[v].z - hc[2] };
                    sc += w[v] * (x[3 * (size_t)v] * r[0] + x[3 * (size_t)v + 1] * r[1] + x[3 * (size_t)v + 2] * r[2]);
                }
                sc = r2 > 0 ? sc / r2 : 0;
                for (uint32_t v = 0; v < no; ++v) {
                    if (!mesh.ok[v]) continue;
                    double r[3] = { s->pos[v].x - hc[0], s->pos[v].y - hc[1], s->pos[v].z - hc[2] };
                    for (int c = 0; c < 3; ++c) x[3 * (size_t)v + (size_t)c] -= sc * r[c];
                }
                kly_vec_push(&samples, x);
            }
        }
    kly_fs_list_free(&names);
    uint32_t ns = samples.len;
    if (ok && (ns < 4 || ns > 64)) {
        snprintf(s->err, s->errn, "face variation: %u samples", ns);
        ok = false;
    }
    /* the weighted Gram matrix and its eigenvectors */
    double *G = kly_alloc(sizeof(double) * (size_t)(ns ? ns : 1) * (ns ? ns : 1));
    double *V = kly_alloc(sizeof(double) * (size_t)(ns ? ns : 1) * (ns ? ns : 1));
    double *ev = kly_alloc(sizeof(double) * (ns ? ns : 1));
    uint32_t order[64];
    if (ok) {
        for (uint32_t i = 0; i < ns; ++i)
            for (uint32_t k = i; k < ns; ++k) {
                double g = 0;
                for (size_t j = 0; j < n3; ++j) g += w[j / 3] * samples.data[i][j] * samples.data[k][j];
                G[i * ns + k] = G[k * ns + i] = g;
            }
        jacobi(G, ns, ev, V);
        for (uint32_t i = 0; i < ns; ++i) order[i] = i;
        for (uint32_t i = 0; i < ns; ++i)
            for (uint32_t k = i + 1; k < ns; ++k)
                if (ev[order[k]] > ev[order[i]]) {
                    uint32_t t = order[i];
                    order[i] = order[k], order[k] = t;
                }
    }
    /* the face sliders' ends (as slider_targets sums them), weighted, for
     * the duplicate check; the nose ends' bend for the smoothness bound */
    KlyVec(double *) ends = { 0 };
    KlyVec(double) nose_bend = { 0 };
    for (int sp = 0; ok && sp < SP_SHAPE_COUNT; ++sp) {
        if (!face_param(sp)) continue;
        for (int side = 1; side >= -1 && ok; side -= 2) {
            bool any = false;
            memset(dense[0], 0, sizeof(double) * n3);
            for (uint32_t i = 0; i < mh_slider_count() && ok; ++i) {
                int rsp, rside;
                const char *path;
                float f;
                mh_slider_row(i, &rsp, &rside, &path, &f);
                if (rsp != sp || rside != side) continue;
                char rel[200];
                snprintf(rel, sizeof rel, "%s.target", path);
                ok = read_dense(s, rel, (double)f, dense[0]);
                any = true;
            }
            if (!any || !ok) continue;
            if (sp == SP_nose_width || sp == SP_nose_length || sp == SP_nose_bridge || sp == SP_nose_tip)
                kly_vec_push(&nose_bend, bend(s, &mesh, dense[0]));
            double *x = kly_alloc(sizeof(double) * n3);
            for (size_t j = 0; j < n3; ++j) x[j] = dense[0][j] * w[j / 3];
            kly_vec_push(&ends, x);
        }
    }
    double bound = 0;
    if (ok && nose_bend.len) {
        qsort(nose_bend.data, nose_bend.len, sizeof(double), cmp_double);
        bound = nose_bend.data[(nose_bend.len - 1) / 2];
    }
    /* the kept components */
    double *comp = kly_alloc(sizeof(double) * n3);
    uint32_t rank = 0;
    for (int pi = 0; ok && pi < PC_COUNT; ++pi) {
        for (;; ++rank) {
            if (rank >= ns || !(ev[order[rank]] > 0)) {
                snprintf(s->err, s->errn, "face variation: only %d components that no slider has", pi);
                ok = false;
                break;
            }
            uint32_t e = order[rank];
            double f = 2.0 / sqrt((double)ns);
            memset(comp, 0, sizeof(double) * n3);
            for (uint32_t k = 0; k < ns; ++k) {
                double c = V[k * ns + e] * f;
                const double *x = samples.data[k];
                for (size_t j = 0; j < n3; ++j) comp[j] += c * x[j];
            }
            /* a duplicate of a face slider's end? (weighted cosine) */
            double cc = 0, worst = 0;
            for (size_t j = 0; j < n3; ++j) cc += w[j / 3] * comp[j] * comp[j];
            for (uint32_t k = 0; k < ends.len; ++k) {
                double d = 0, bb = 0;
                for (size_t j = 0; j < n3; ++j) {
                    double wj = w[j / 3];
                    d += comp[j] * ends.data[k][j];
                    if (wj > 0) bb += ends.data[k][j] * ends.data[k][j] / wj;
                }
                double cs = cc > 0 && bb > 0 ? fabs(d) / sqrt(cc * bb) : 0;
                if (cs > worst) worst = cs;
            }
            if (worst <= DUP_COS) break;
        }
        if (!ok) break;
        rank++;
        /* the falloff, the sign, the rigid parts, mirror symmetry */
        for (uint32_t v = 0; v < no; ++v)
            for (int c = 0; c < 3; ++c) comp[3 * (size_t)v + (size_t)c] *= w[v];
        /* the sign: the reference's mean over the body's skin */
        double rsum = 0;
        uint32_t rn = 0;
        for (uint32_t v = 0; v < no; ++v) {
            if (!mesh.ok[v] || o->vgroup[v] != body) continue;
            int ax = mh_face_pc_ref((uint32_t)pi, b->l0, s->pos[v]);
            if (ax < 0) continue;
            rsum += comp[3 * (size_t)v + (size_t)ax];
            rn++;
        }
        double rmean = rn ? rsum / (double)rn : 0;
        if (!(fabs(rmean) >= REF_MIN)) {
            snprintf(s->err, s->errn, "face variation %s: its reference moves %.5f m (%u vertices)", char_shape_param_id(g_pcs[pi]), rmean, rn);
            ok = false;
            break;
        }
        if (rmean < 0)
            for (size_t j = 0; j < n3; ++j) comp[j] = -comp[j];
        for (uint32_t gi = 0; gi < o->ngroups; ++gi) {
            const char *gn = o->gname[gi];
            if (!rigid_group(gn) && strncmp(gn, "joint-", 6) != 0) continue;
            double cen[3] = { 0, 0, 0 };
            uint32_t cnt = 0;
            for (uint32_t v = 0; v < no; ++v)
                if (o->vgroup[v] == (int32_t)gi) cen[0] += s->pos[v].x, cen[1] += s->pos[v].y, cen[2] += s->pos[v].z, cnt++;
            if (!cnt) continue;
            for (int k = 0; k < 3; ++k) cen[k] /= (double)cnt;
            double mean[3] = { 0, 0, 0 };
            uint32_t near = 0;
            for (uint32_t v = 0; v < no; ++v) {
                if (!mesh.ok[v]) continue;
                double dx = s->pos[v].x - cen[0], dy = s->pos[v].y - cen[1], dz = s->pos[v].z - cen[2];
                if (dx * dx + dy * dy + dz * dz > RIGID_REACH * RIGID_REACH) continue;
                for (int k = 0; k < 3; ++k) mean[k] += comp[3 * (size_t)v + (size_t)k];
                near++;
            }
            for (int k = 0; k < 3; ++k) mean[k] = near ? mean[k] / (double)near : 0;
            for (uint32_t v = 0; v < no; ++v)
                if (o->vgroup[v] == (int32_t)gi)
                    for (int k = 0; k < 3; ++k) comp[3 * (size_t)v + (size_t)k] = mean[k];
        }
        for (uint32_t v = 0; v < no; ++v) {
            uint32_t mv = s->omirror[v];
            double *a = &comp[3 * (size_t)v];
            if (s->pos[v].x == 0) {
                a[0] = 0;
                continue;
            }
            if (s->pos[v].x < 0 || mv == UINT32_MAX) continue;
            double *am = &comp[3 * (size_t)mv];
            double x = 0.5 * (a[0] - am[0]), y = 0.5 * (a[1] + am[1]), z = 0.5 * (a[2] + am[2]);
            a[0] = x, a[1] = y, a[2] = z;
            am[0] = -x, am[1] = y, am[2] = z;
        }
        /* smooth enough? */
        double bd = bend(s, &mesh, comp);
        if (!(bd <= bound)) {
            snprintf(s->err, s->errn, "face variation %s bends the face by %.4f (the nose sliders' median: %.4f)", char_shape_param_id(g_pcs[pi]), bd, bound);
            ok = false;
            break;
        }
        int sp = g_pcs[pi];
        char name[48];
        float lo, hi;
        char_shape_param_range(sp, &lo, &hi);
        memcpy(s->acc, comp, sizeof(double) * n3);
        snprintf(name, sizeof name, "%s+", char_shape_param_id(sp));
        s->emit_param(s->ctx, name, sp, 1, hi);
        for (size_t j = 0; j < n3; ++j) s->acc[j] = -comp[j];
        snprintf(name, sizeof name, "%s-", char_shape_param_id(sp));
        s->emit_param(s->ctx, name, sp, -1, lo);
    }
    kly_free(comp);
    kly_free(G);
    kly_free(V);
    kly_free(ev);
    for (uint32_t i = 0; i < samples.len; ++i) kly_free(samples.data[i]);
    for (uint32_t i = 0; i < ends.len; ++i) kly_free(ends.data[i]);
    kly_vec_free(&samples);
    kly_vec_free(&ends);
    kly_vec_free(&nose_bend);
    for (int k = 0; k < 3; ++k) kly_free(dense[k]);
    kly_free(tmp);
    kly_free(w);
    mesh_free(&mesh);
    return ok;
}
