/* Attachments authored on the template and fitted to any body by shared-
 * topology transfer: hair, facial hair and garments.
 *
 * Shells (hair caps, beards, close-fitting garments) are copies of template
 * faces offset along the normals; each vertex is bound to the template
 * vertex it came from, so on any body it sits at that vertex's new
 * position plus the same offset. Free-standing geometry (long hair, braids,
 * locs, skirts, coat hems) binds to the nearest template triangle with an
 * offset in that triangle's frame. Morph targets transfer through the same
 * bindings, and after evaluation every bound vertex is pushed out of the
 * body to its layer's clearance, so clothing never cuts into the body and
 * outer layers stay outside inner ones. */
#include "character_internal.h"

#include <math.h>
#include <stdlib.h>

#include "kly/job.h"

void attach_free(CharAttach *a) {
    kly_vec_free(&a->p);
    kly_vec_free(&a->uv);
    kly_vec_free(&a->tri);
    kly_vec_free(&a->bind);
    kly_vec_free(&a->weld);
    kly_vec_free(&a->col);
    kly_vec_free(&a->dir);
    kly_vec_free(&a->tri_lod[0]);
    kly_vec_free(&a->tri_lod[1]);
    kly_vec_free(&a->tri_face);
    memset(a, 0, sizeof *a);
}

/* ---- triangle grid ---- */

/* Dense uniform grid of the mesh's quads (each two triangles, 2q and
 * 2q + 1) over its bounds: each cell lists the quads whose bounds touch it,
 * in quad order (a flat table: cell c's entries are
 * cell_tri[cell_start[c] .. cell_start[c + 1])). Quads are added, then
 * grid_finish builds the table. */
typedef struct TriGrid {
    float cell;
    KlyVec3 lo;
    int nx, ny, nz;
    uint32_t *cell_start, *cell_tri;
    KlyVec(uint32_t) tri;   /* 3 indices per triangle */
    KlyVec(KlyVec4) sphere; /* per quad: bounding sphere (centre, radius) */
    KlyVec(int32_t) span;   /* per quad: cell range x0, y0, z0, x1, y1, z1 */
    uint32_t *stamp;        /* per quad: last query that tested it */
    uint32_t query;
    const KlyVec3 *p;
} TriGrid;

static int cell_index(const TriGrid *g, int x, int y, int z) {
    if (x < 0 || y < 0 || z < 0 || x >= g->nx || y >= g->ny || z >= g->nz) return -1;
    return (z * g->ny + y) * g->nx + x;
}

static void grid_cell_of(const TriGrid *g, KlyVec3 p, int *x, int *y, int *z) {
    *x = (int)floorf((p.x - g->lo.x) / g->cell);
    *y = (int)floorf((p.y - g->lo.y) / g->cell);
    *z = (int)floorf((p.z - g->lo.z) / g->cell);
}

/* Quad abcd as triangles abc and acd, written as the grid's quad q (its
 * arrays sized for it). */
static void grid_put(TriGrid *g, uint32_t q, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t ids[6] = { a, b, c, a, c, d };
    memcpy(&g->tri.data[6 * q], ids, sizeof ids);
    KlyVec3 lo = kly_v3_min(kly_v3_min(g->p[a], g->p[b]), kly_v3_min(g->p[c], g->p[d]));
    KlyVec3 hi = kly_v3_max(kly_v3_max(g->p[a], g->p[b]), kly_v3_max(g->p[c], g->p[d]));
    {
        KlyVec3 m = kly_v3_scale(kly_v3_add(lo, hi), 0.5f);
        float r2 = fmaxf(fmaxf(kly_v3_len2(kly_v3_sub(m, g->p[a])), kly_v3_len2(kly_v3_sub(m, g->p[b]))),
                         fmaxf(kly_v3_len2(kly_v3_sub(m, g->p[c])), kly_v3_len2(kly_v3_sub(m, g->p[d]))));
        g->sphere.data[q] = kly_v4(m.x, m.y, m.z, sqrtf(r2) * 1.0001f + 1e-6f);
    }
    int x0, y0, z0, x1, y1, z1;
    grid_cell_of(g, lo, &x0, &y0, &z0);
    grid_cell_of(g, hi, &x1, &y1, &z1);
    x0 = KLY_MAX(x0, 0), y0 = KLY_MAX(y0, 0), z0 = KLY_MAX(z0, 0);
    x1 = KLY_MIN(x1, g->nx - 1), y1 = KLY_MIN(y1, g->ny - 1), z1 = KLY_MIN(z1, g->nz - 1);
    int32_t sp[6] = { x0, y0, z0, x1, y1, z1 };
    memcpy(&g->span.data[6 * q], sp, sizeof sp);
}
/* A quad abcd as triangles abc and acd. */
static void grid_add(TriGrid *g, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint32_t q = g->sphere.len;
    kly_vec_resize(&g->tri, 6 * (q + 1));
    kly_vec_resize(&g->sphere, q + 1);
    kly_vec_resize(&g->span, 6 * (q + 1));
    grid_put(g, q, a, b, c, d);
}

/* The cell table from the added quads (counting sort). */
static void grid_finish(TriGrid *g) {
    size_t cells = (size_t)g->nx * g->ny * g->nz;
    uint32_t nt = g->tri.len / 6;
    g->cell_start = kly_calloc(cells + 1, sizeof(uint32_t));
    for (uint32_t t = 0; t < nt; ++t) {
        const int32_t *sp = &g->span.data[6 * t];
        for (int z = sp[2]; z <= sp[5]; ++z)
            for (int y = sp[1]; y <= sp[4]; ++y)
                for (int x = sp[0]; x <= sp[3]; ++x) g->cell_start[cell_index(g, x, y, z) + 1]++;
    }
    for (size_t c = 0; c < cells; ++c) g->cell_start[c + 1] += g->cell_start[c];
    g->cell_tri = kly_alloc(sizeof(uint32_t) * (g->cell_start[cells] + 1));
    uint32_t *fill = kly_alloc(sizeof(uint32_t) * (cells ? cells : 1));
    memcpy(fill, g->cell_start, sizeof(uint32_t) * cells);
    for (uint32_t t = 0; t < nt; ++t) {
        const int32_t *sp = &g->span.data[6 * t];
        for (int z = sp[2]; z <= sp[5]; ++z)
            for (int y = sp[1]; y <= sp[4]; ++y)
                for (int x = sp[0]; x <= sp[3]; ++x) g->cell_tri[fill[cell_index(g, x, y, z)]++] = t;
    }
    kly_free(fill);
    g->stamp = kly_calloc(nt ? nt : 1, sizeof(uint32_t));
    g->query = 0;
}

/* Allocates the grid over the bounds of the triangles that will be added. */
static void grid_init(TriGrid *g, const KlyVec3 *p, KlyAabb bounds, float cell) {
    memset(g, 0, sizeof *g);
    g->cell = cell;
    g->p = p;
    g->lo = kly_v3_sub(bounds.min, kly_v3(cell, cell, cell));
    KlyVec3 ext = kly_v3_sub(kly_v3_add(bounds.max, kly_v3(cell, cell, cell)), g->lo);
    g->nx = (int)(ext.x / cell) + 1, g->ny = (int)(ext.y / cell) + 1, g->nz = (int)(ext.z / cell) + 1;
}

static void grid_build(TriGrid *g, const CharBase *b, const KlyVec3 *p, uint32_t part_mask, const uint8_t *removed, float cell) {
    KlyAabb bb = kly_aabb_empty();
    for (uint32_t v = 0; v < b->nv; ++v) kly_aabb_expand(&bb, p[v]);
    grid_init(g, p, bb, cell);
    kly_vec_reserve(&g->tri, 6 * b->nf);
    kly_vec_reserve(&g->sphere, b->nf);
    kly_vec_reserve(&g->span, 6 * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (removed && removed[f]) continue;
        if (!(part_mask & GB(b->ftag[f].part)) || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        const uint32_t *q = &b->quads[4 * f];
        grid_add(g, q[0], q[1], q[2], q[3]);
    }
    grid_finish(g);
}

/* A grid of the mesh's faces `faces` (n, ascending) over bounds, on the
 * job system's workers when there is one: the quads filled by ranges, the
 * cell table counted by GRID_PARTS fixed ranges of quads and filled with
 * each cell's quads in quad order (each range's after the ranges before
 * it): the same table as grid_add one quad after another, then
 * grid_finish. */
#define GRID_PARTS 8
typedef struct GridJob {
    TriGrid *g;
    const CharBase *b;
    const uint32_t *faces;
    uint32_t n, cells;
    uint32_t *cnt; /* GRID_PARTS x cells: counts, then each part's next slot */
    uint32_t sum[GRID_PARTS + 1];
} GridJob;
static uint32_t grid_part_lo(const GridJob *j, uint32_t k) { return (uint32_t)((uint64_t)j->n * k / GRID_PARTS); }
static void grid_job_count(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    GridJob *j = ctx;
    KLY_UNUSED(chunk);
    TriGrid *g = j->g;
    for (uint32_t k = begin; k < end; ++k) {
        uint32_t *cnt = j->cnt + (size_t)k * j->cells;
        for (uint32_t i = grid_part_lo(j, k); i < grid_part_lo(j, k + 1); ++i) {
            const uint32_t *q = &j->b->quads[4 * j->faces[i]];
            grid_put(g, i, q[0], q[1], q[2], q[3]);
            const int32_t *sp = &g->span.data[6 * i];
            for (int z = sp[2]; z <= sp[5]; ++z)
                for (int y = sp[1]; y <= sp[4]; ++y)
                    for (int x = sp[0]; x <= sp[3]; ++x) cnt[cell_index(g, x, y, z)]++;
        }
    }
}
/* cells by GRID_PARTS ranges: their totals, then (after the ranges'
 * prefix) each cell's start and each part's first slot in it */
static uint32_t grid_cell_lo(const GridJob *j, uint32_t r) { return (uint32_t)((uint64_t)j->cells * r / GRID_PARTS); }
static void grid_job_sum(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    GridJob *j = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t r = begin; r < end; ++r) {
        uint32_t s = 0;
        for (uint32_t c = grid_cell_lo(j, r); c < grid_cell_lo(j, r + 1); ++c)
            for (uint32_t k = 0; k < GRID_PARTS; ++k) s += j->cnt[(size_t)k * j->cells + c];
        j->sum[r + 1] = s;
    }
}
static void grid_job_offsets(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    GridJob *j = ctx;
    KLY_UNUSED(chunk);
    for (uint32_t r = begin; r < end; ++r) {
        uint32_t at = j->sum[r];
        for (uint32_t c = grid_cell_lo(j, r); c < grid_cell_lo(j, r + 1); ++c) {
            j->g->cell_start[c] = at;
            for (uint32_t k = 0; k < GRID_PARTS; ++k) {
                uint32_t *e = &j->cnt[(size_t)k * j->cells + c], n = *e;
                *e = at, at += n;
            }
        }
    }
}
static void grid_job_fill(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    GridJob *j = ctx;
    KLY_UNUSED(chunk);
    TriGrid *g = j->g;
    for (uint32_t k = begin; k < end; ++k) {
        uint32_t *next = j->cnt + (size_t)k * j->cells;
        for (uint32_t i = grid_part_lo(j, k); i < grid_part_lo(j, k + 1); ++i) {
            const int32_t *sp = &g->span.data[6 * i];
            for (int z = sp[2]; z <= sp[5]; ++z)
                for (int y = sp[1]; y <= sp[4]; ++y)
                    for (int x = sp[0]; x <= sp[3]; ++x) g->cell_tri[next[cell_index(g, x, y, z)]++] = i;
        }
    }
}
static void grid_build_faces(TriGrid *g, const CharBase *b, const KlyVec3 *p, KlyAabb bounds, float cell, const uint32_t *faces, uint32_t n,
                             KlyJobSystem *jobs) {
    grid_init(g, p, bounds, cell);
    kly_vec_resize(&g->tri, 6 * n);
    kly_vec_resize(&g->sphere, n);
    kly_vec_resize(&g->span, 6 * n);
    GridJob j = { g, b, faces, n, (uint32_t)((size_t)g->nx * g->ny * g->nz), NULL, { 0 } };
    j.cnt = kly_calloc((size_t)GRID_PARTS * j.cells + 1, sizeof(uint32_t));
    kly_job_parallel_for(jobs, GRID_PARTS, 1, grid_job_count, &j);
    kly_job_parallel_for(jobs, GRID_PARTS, 1, grid_job_sum, &j);
    for (uint32_t r = 0; r < GRID_PARTS; ++r) j.sum[r + 1] += j.sum[r];
    g->cell_start = kly_alloc(sizeof(uint32_t) * ((size_t)j.cells + 1));
    g->cell_start[j.cells] = j.sum[GRID_PARTS];
    g->cell_tri = kly_alloc(sizeof(uint32_t) * ((size_t)j.sum[GRID_PARTS] + 1));
    kly_job_parallel_for(jobs, GRID_PARTS, 1, grid_job_offsets, &j);
    kly_job_parallel_for(jobs, GRID_PARTS, 1, grid_job_fill, &j);
    kly_free(j.cnt);
    g->stamp = kly_calloc(n ? n : 1, sizeof(uint32_t));
    g->query = 0;
}
/* The mesh's faces a full push grid holds. */
static uint32_t push_faces(const CharBase *b, const uint8_t *removed, uint32_t *faces) {
    uint32_t n = 0;
    for (uint32_t f = 0; f < b->nf; ++f)
        if (!(removed && removed[f]) && !(b->ftag[f].flags & FL_ANALYTIC)) faces[n++] = f;
    return n;
}

static void grid_free(TriGrid *g) {
    kly_free(g->cell_start);
    kly_free(g->cell_tri);
    kly_free(g->stamp);
    kly_vec_free(&g->tri);
    kly_vec_free(&g->sphere);
    kly_vec_free(&g->span);
}

/* Closest point on triangle abc to p (Ericson), with barycentrics of b, c. */
static KlyVec3 closest_on_tri(KlyVec3 p, KlyVec3 a, KlyVec3 b, KlyVec3 c, float *ou, float *ov) {
    KlyVec3 ab = kly_v3_sub(b, a), ac = kly_v3_sub(c, a), ap = kly_v3_sub(p, a);
    float d1 = kly_v3_dot(ab, ap), d2 = kly_v3_dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return *ou = 0, *ov = 0, a;
    KlyVec3 bp = kly_v3_sub(p, b);
    float d3 = kly_v3_dot(ab, bp), d4 = kly_v3_dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return *ou = 1, *ov = 0, b;
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        float v = d1 / (d1 - d3);
        *ou = v, *ov = 0;
        return kly_v3_add(a, kly_v3_scale(ab, v));
    }
    KlyVec3 cp = kly_v3_sub(p, c);
    float d5 = kly_v3_dot(ab, cp), d6 = kly_v3_dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return *ou = 0, *ov = 1, c;
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        float w = d2 / (d2 - d6);
        *ou = 0, *ov = w;
        return kly_v3_add(a, kly_v3_scale(ac, w));
    }
    float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        *ou = 1 - w, *ov = w;
        return kly_v3_add(b, kly_v3_scale(kly_v3_sub(c, b), w));
    }
    float den = 1.0f / (va + vb + vc), v = vb * den, w = vc * den;
    *ou = v, *ov = w;
    return kly_v3_add(a, kly_v3_add(kly_v3_scale(ab, v), kly_v3_scale(ac, w)));
}

/* Nearest triangle to p (ties: the lower triangle index). With `within`,
 * only triangles closer than reach count (others are rejected by their
 * bounding spheres first). Rings of cells grow around p's cell until the
 * nearest found is closer than anything outside the searched cube can be;
 * a triangle listed in several cells is tested once per query. */
static bool grid_nearest_q(const TriGrid *g, uint32_t *stamp, uint32_t stamp_n, uint32_t *query, KlyVec3 p, float reach, bool within, uint32_t *tri,
                           KlyVec3 *q, float *u, float *v) {
    int r = (int)ceilf(reach / g->cell);
    int cx, cy, cz;
    grid_cell_of(g, p, &cx, &cy, &cz);
    /* p's distance to its own cell's faces: what the cube of ring k adds to k cells */
    float fx = p.x - (g->lo.x + (float)cx * g->cell), fy = p.y - (g->lo.y + (float)cy * g->cell);
    float fz = p.z - (g->lo.z + (float)cz * g->cell);
    float m0 = fminf(fminf(fminf(fx, g->cell - fx), fminf(fy, g->cell - fy)), fminf(fz, g->cell - fz)) - 1e-5f;
    m0 = m0 > 0 ? m0 : 0;
    if (++*query == 0) {
        memset(stamp, 0, sizeof(uint32_t) * stamp_n);
        *query = 1;
    }
    uint32_t qid = *query;
    float best = within ? reach * reach : 1e30f, best_r = sqrtf(best); /* best_r: sqrtf(best) */
    bool found = false;
    for (int ring = 0; ring <= r; ++ring) {
        for (int z = cz - ring; z <= cz + ring; ++z)
            for (int y = cy - ring; y <= cy + ring; ++y)
                for (int x = cx - ring; x <= cx + ring; ++x) {
                    if (ring && abs(x - cx) != ring && abs(y - cy) != ring && abs(z - cz) != ring) continue;
                    int ci = cell_index(g, x, y, z);
                    if (ci < 0) continue;
                    for (uint32_t e = g->cell_start[ci]; e < g->cell_start[ci + 1]; ++e) {
                        uint32_t qi = g->cell_tri[e];
                        if (stamp[qi] == qid) continue;
                        stamp[qi] = qid;
                        if (within) {
                            const KlyVec4 *sp = &g->sphere.data[qi];
                            float dx = p.x - sp->x, dy = p.y - sp->y, dz = p.z - sp->z, rr = best_r + sp->w;
                            if (dx * dx + dy * dy + dz * dz > rr * rr) continue;
                        }
                        for (uint32_t t = 2 * qi; t < 2 * qi + 2; ++t) {
                            const uint32_t *ti = &g->tri.data[3 * t];
                            float uu, vv;
                            KlyVec3 c = closest_on_tri(p, g->p[ti[0]], g->p[ti[1]], g->p[ti[2]], &uu, &vv);
                            float d = kly_v3_len2(kly_v3_sub(p, c));
                            if (d < best || (found && d == best && t < *tri)) {
                                best = d, *tri = t, *q = c, *u = uu, *v = vv;
                                best_r = sqrtf(best);
                                found = true;
                            }
                        }
                    }
                }
        /* anything outside the searched cube is at least this far */
        float outside = (float)ring * g->cell + m0;
        if (found && best_r < outside) break;
        if (within && !found && outside >= reach) break;
    }
    return found;
}

static bool grid_nearest(TriGrid *g, KlyVec3 p, float reach, uint32_t *tri, KlyVec3 *q, float *u, float *v) {
    return grid_nearest_q(g, g->stamp, g->tri.len / 6, &g->query, p, reach, false, tri, q, u, v);
}

static void tri_frame(KlyVec3 a, KlyVec3 b, KlyVec3 c, KlyVec3 *n, KlyVec3 *t1, KlyVec3 *t2) {
    *n = kly_v3_norm(kly_v3_cross(kly_v3_sub(b, a), kly_v3_sub(c, a)));
    *t1 = kly_v3_norm(kly_v3_sub(b, a));
    *t2 = kly_v3_cross(*n, *t1);
}

void attach_bind(const CharBase *b, CharAttach *a, uint32_t part_mask) {
    TriGrid g;
    grid_build(&g, b, b->v0, part_mask, NULL, 0.03f);
    for (uint32_t i = 0; i < a->p.len; ++i) {
        CharBind *bd = &a->bind.data[i];
        if (bd->kind != 1) continue;
        uint32_t t = 0;
        KlyVec3 q;
        float u, v;
        if (!grid_nearest(&g, a->p.data[i], 0.4f, &t, &q, &u, &v)) {
            bd->kind = 0, bd->a = 0, bd->off = kly_v3(0, 0, 0);
            continue;
        }
        const uint32_t *ti = &g.tri.data[3 * t];
        KlyVec3 n, t1, t2;
        tri_frame(b->v0[ti[0]], b->v0[ti[1]], b->v0[ti[2]], &n, &t1, &t2);
        KlyVec3 d = kly_v3_sub(a->p.data[i], q);
        bd->kind = 1;
        bd->a = ti[0], bd->b = ti[1], bd->c = ti[2];
        bd->u = u, bd->v = v;
        bd->off = kly_v3(kly_v3_dot(d, n), kly_v3_dot(d, t1), kly_v3_dot(d, t2));
    }
    grid_free(&g);
}

void attach_bind_near(const CharBase *b, CharAttach *a, uint32_t part_mask, float reach) {
    /* a finer grid, and the search bounded (its quads culled by their
     * bounding spheres): thousands of lock vertices bind in milliseconds */
    TriGrid g;
    grid_build(&g, b, b->v0, part_mask, NULL, 0.012f);
    bool rest = false;
    for (uint32_t i = 0; i < a->p.len; ++i) {
        CharBind *bd = &a->bind.data[i];
        if (bd->kind == 0) continue;
        uint32_t t = 0;
        KlyVec3 q;
        float u, v;
        if (!grid_nearest_q(&g, g.stamp, g.tri.len / 6, &g.query, a->p.data[i], reach, true, &t, &q, &u, &v)) {
            rest = true; /* farther: the general search below */
            continue;
        }
        const uint32_t *ti = &g.tri.data[3 * t];
        KlyVec3 n, t1, t2;
        tri_frame(b->v0[ti[0]], b->v0[ti[1]], b->v0[ti[2]], &n, &t1, &t2);
        KlyVec3 d = kly_v3_sub(a->p.data[i], q);
        bd->kind = 2; /* bound here; attach_bind skips it (set back to 1 below) */
        bd->a = ti[0], bd->b = ti[1], bd->c = ti[2];
        bd->u = u, bd->v = v;
        bd->off = kly_v3(kly_v3_dot(d, n), kly_v3_dot(d, t1), kly_v3_dot(d, t2));
    }
    grid_free(&g);
    if (rest) {
        /* attach_bind binds kind 1 vertices: the others wait as kind 2 */
        attach_bind(b, a, part_mask);
    }
    for (uint32_t i = 0; i < a->p.len; ++i)
        if (a->bind.data[i].kind == 2) a->bind.data[i].kind = 1;
}

/* ---- evaluation ---- */

static void blend_skin(const CharBase *b, const uint32_t *v, const float *w, int n, CharSkinW *out) {
    uint16_t j[12];
    float s[12];
    int m = 0;
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < 4; ++k) {
            float x = b->sw[v[i]][k] * w[i];
            if (x <= 0) continue;
            uint16_t jj = b->sj[v[i]][k];
            int at = -1;
            for (int q = 0; q < m; ++q)
                if (j[q] == jj) at = q;
            if (at < 0) j[m] = jj, s[m] = 0, at = m++;
            s[at] += x;
        }
    memset(out, 0, sizeof *out);
    float total = 0;
    for (int k = 0; k < 4; ++k) {
        int best = -1;
        for (int q = 0; q < m; ++q)
            if (s[q] > 0 && (best < 0 || s[q] > s[best] || (s[q] == s[best] && j[q] < j[best]))) best = q;
        if (best < 0) break;
        out->j[k] = j[best];
        out->w[k] = s[best];
        total += s[best];
        s[best] = -1;
    }
    for (int k = 0; k < 4; ++k) out->w[k] = total > 0 ? out->w[k] / total : (k == 0 ? 1.0f : 0.0f);
}

/* BIND_MHCLO (MakeHuman's clothes binding, read from the .mhclo data):
 * weights on three vertices plus an offset whose components scale with
 * the distance along their axis between two reference vertices, over its
 * value when the asset was fitted (x_scale, y_scale, z_scale). Fixed
 * evaluation order, so the same positions give the same bits. */
void attach_mhclo_verts(const CharBind *bd, const CharBindScale *sc, uint32_t out[9]) {
    out[0] = bd->a, out[1] = bd->b, out[2] = bd->c;
    for (int k = 0; k < 3; ++k) {
        bool on = sc && sc->d0[k] > 0;
        out[3 + 2 * k] = on ? sc->a[k] : bd->a;
        out[4 + 2 * k] = on ? sc->b[k] : bd->a;
    }
}

KlyVec3 attach_mhclo_eval_at(const CharBind *bd, const CharBindScale *sc, const KlyVec3 q[9]) {
    float s[3];
    for (int k = 0; k < 3; ++k) {
        if (!sc || !(sc->d0[k] > 0)) {
            s[k] = 1.0f;
            continue;
        }
        float da = k == 0 ? q[3].x : k == 1 ? q[5].y : q[7].z, db = k == 0 ? q[4].x : k == 1 ? q[6].y : q[8].z;
        s[k] = fabsf(da - db) / sc->d0[k];
    }
    KlyVec3 p = kly_v3_add(kly_v3_add(kly_v3_scale(q[0], bd->u), kly_v3_scale(q[1], bd->v)), kly_v3_scale(q[2], bd->w));
    return kly_v3_add(p, kly_v3(bd->off.x * s[0], bd->off.y * s[1], bd->off.z * s[2]));
}

KlyVec3 attach_mhclo_eval(const CharBind *bd, const CharBindScale *sc, const KlyVec3 *p) {
    uint32_t v[9];
    KlyVec3 q[9];
    attach_mhclo_verts(bd, sc, v);
    for (int i = 0; i < 9; ++i) q[i] = p[v[i]];
    return attach_mhclo_eval_at(bd, sc, q);
}

KlyVec3 attach_eval_point(const CharAttach *a, const CharPose *ps, uint32_t i) {
    const CharBind *bd = &a->bind.data[i];
    float S = ps->scale;
    if (bd->kind == 0) return kly_v3_add(ps->p[bd->a], kly_v3_scale(ps->n[bd->a], bd->off.x * S));
    KlyVec3 pa = ps->p[bd->a], pb = ps->p[bd->b], pc = ps->p[bd->c];
    KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd->u - bd->v), kly_v3_scale(pb, bd->u)), kly_v3_scale(pc, bd->v));
    KlyVec3 n, t1, t2;
    tri_frame(pa, pb, pc, &n, &t1, &t2);
    return kly_v3_add(q, kly_v3_scale(kly_v3_add(kly_v3_add(kly_v3_scale(n, bd->off.x), kly_v3_scale(t1, bd->off.y)), kly_v3_scale(t2, bd->off.z)), S));
}

void attach_eval(const CharAttach *a, const CharPose *ps, CharPart *out) {
    const CharBase *b = ps->base;
    out->material = a->material;
    out->kind = PART_BOUND;
    out->min_gap = a->min_gap;
    float S = ps->scale;
    for (uint32_t i = 0; i < a->p.len; ++i) {
        const CharBind *bd = &a->bind.data[i];
        KlyVec3 p;
        CharSkinW s;
        if (bd->kind == 0) {
            p = kly_v3_add(ps->p[bd->a], kly_v3_scale(ps->n[bd->a], bd->off.x * S));
            for (int k = 0; k < 4; ++k) s.j[k] = b->sj[bd->a][k], s.w[k] = b->sw[bd->a][k];
        } else {
            KlyVec3 pa = ps->p[bd->a], pb = ps->p[bd->b], pc = ps->p[bd->c];
            KlyVec3 q = kly_v3_add(kly_v3_add(kly_v3_scale(pa, 1.0f - bd->u - bd->v), kly_v3_scale(pb, bd->u)), kly_v3_scale(pc, bd->v));
            KlyVec3 n, t1, t2;
            tri_frame(pa, pb, pc, &n, &t1, &t2);
            p = kly_v3_add(q, kly_v3_scale(kly_v3_add(kly_v3_add(kly_v3_scale(n, bd->off.x), kly_v3_scale(t1, bd->off.y)),
                                                      kly_v3_scale(t2, bd->off.z)),
                                           S));
            uint32_t v3[3] = { bd->a, bd->b, bd->c };
            float w3[3] = { 1.0f - bd->u - bd->v, bd->u, bd->v };
            blend_skin(b, v3, w3, 3, &s);
        }
        kly_vec_push(&out->p, p);
        kly_vec_push(&out->n, kly_v3(0, 1, 0));
        kly_vec_push(&out->uv, a->uv.data[i]);
        kly_vec_push(&out->skin, s);
        kly_vec_push(&out->bind, *bd);
    }
    for (uint32_t i = 0; i < a->tri.len; ++i) kly_vec_push(&out->tri, a->tri.data[i]);
    for (int l = 0; l < 2; ++l)
        for (uint32_t i = 0; i < a->tri_lod[l].len; ++i) kly_vec_push(&out->tri_lod[l], a->tri_lod[l].data[i]);
    if (a->weld.len == a->p.len)
        for (uint32_t i = 0; i < a->weld.len; ++i) kly_vec_push(&out->weld, a->weld.data[i]);
    if (a->col.len == a->p.len)
        for (uint32_t i = 0; i < a->col.len; ++i) kly_vec_push(&out->col, a->col.data[i]);
    if (a->dir.len == a->p.len)
        for (uint32_t i = 0; i < a->dir.len; ++i) kly_vec_push(&out->dir, a->dir.data[i]);
    part_normals(out);
}

/* Whether x is a or shares a face with a. */
static bool near_vertex(const CharBase *b, uint32_t a, uint32_t x) {
    if (a == x) return true;
    for (uint32_t k = b->vf_start[a]; k < b->vf_start[a + 1]; ++k) {
        const uint32_t *q = &b->quads[4 * b->vf_list[k]];
        if (q[0] == x || q[1] == x || q[2] == x || q[3] == x) return true;
    }
    return false;
}

/* Signed distance from p to the faces around welded vertex a (the
 * bound vertex's own neighbourhood), by face normals. */
static float ring_clearance(const CharBase *b, const CharPose *ps, uint32_t a, KlyVec3 p) {
    float best = 1e9f, sd = 1e9f;
    for (uint32_t k = b->vf_start[a]; k < b->vf_start[a + 1]; ++k) {
        const uint32_t *q = &b->quads[4 * b->vf_list[k]];
        for (int t = 0; t < 2; ++t) {
            KlyVec3 x = ps->p[q[0]], y = ps->p[q[t + 1]], z = ps->p[q[t + 2]];
            float u, v;
            KlyVec3 c = closest_on_tri(p, x, y, z, &u, &v);
            float d = kly_v3_dist(p, c);
            if (d < best) {
                KlyVec3 fn = kly_v3_cross(kly_v3_sub(y, x), kly_v3_sub(z, x));
                best = d;
                sd = kly_v3_dot(kly_v3_sub(p, c), fn) < 0 ? -d : d;
            }
        }
    }
    return sd;
}

/* ring_clearance(...) >= gap, decided cheaply where it can be: p at least
 * gap above the plane of every triangle around a is at least that far from
 * each of them, on their outside (the same decision, without the closest
 * points). */
static bool ring_clear(const CharBase *b, const CharPose *ps, uint32_t a, KlyVec3 p, float gap) {
    bool planes = true;
    for (uint32_t k = b->vf_start[a]; k < b->vf_start[a + 1] && planes; ++k) {
        const uint32_t *q = &b->quads[4 * b->vf_list[k]];
        for (int t = 0; t < 2 && planes; ++t) {
            KlyVec3 x = ps->p[q[0]], y = ps->p[q[t + 1]], z = ps->p[q[t + 2]];
            KlyVec3 fn = kly_v3_cross(kly_v3_sub(y, x), kly_v3_sub(z, x));
            float sd = kly_v3_dot(kly_v3_sub(p, x), fn), n2 = kly_v3_len2(fn);
            planes = n2 > 0 && sd > 0 && sd * sd >= gap * gap * n2;
        }
    }
    return planes || ring_clearance(b, ps, a, p) >= gap;
}

bool attach_ring_clear(const CharBase *b, const CharPose *ps, uint32_t a, KlyVec3 p, float gap) { return ring_clear(b, ps, a, p, gap); }

/* The grids queries go to: a partial one (triangles near what moved) for
 * points inside `inner`, else the full body grid. Both are built before
 * the vertices are pushed and only read while they are, so vertices can be
 * pushed on any thread; each chunk of vertices queries with its own stamps
 * (PushQuery). A query that needs the full grid before it is built marks
 * its vertex for a second pass (the result is the same either way: every
 * vertex's push depends on nothing but the body and its own input). */
typedef struct PushGrids {
    const CharBase *b;
    const CharPose *ps;
    const uint8_t *removed;
    TriGrid part, full;
    bool have_part, have_full;
    const struct DirtyGrid *inner; /* NULL: always the full grid */
} PushGrids;
typedef struct PushQuery {
    const PushGrids *pg;
    uint32_t *stamp, stamp_n, *query;
    bool need_full;
} PushQuery;
static bool push_nearest(PushQuery *pq, KlyVec3 p, float reach, uint32_t *t, KlyVec3 *q, float *u, float *v, const TriGrid **used);

/* One vertex pushed out to its clearance (see attach_push_out); stops
 * early (pq->need_full) when a query needs the full grid that isn't built. */
static KlyVec3 push_vertex(const CharBase *b, const CharPose *ps, PushQuery *pq, const CharBind *bd, float gap0, KlyVec3 p) {
    /* shells keep the clearance their crease allowed */
    float gap = gap0 * (bd && bd->kind == 0 && bd->off.y > 0 ? bd->off.y : 1.0f);
    if (gap < 1e-5f) return p;
    /* shell vertices away from creases sit at their own offset, which
     * is at least their clearance: nothing else can reach them; near a
     * crease they stay too when no other surface comes within the
     * clearance (a short search) */
    if (bd && bd->kind == 0 && bd->off.z < 1.5f && bd->off.x * ps->scale >= gap && ring_clear(b, ps, bd->a, p, gap)) {
        if (bd->off.z == 0.0f) return p;
        uint32_t t = 0;
        KlyVec3 q;
        float u, v;
        const TriGrid *g;
        if (!push_nearest(pq, p, gap, &t, &q, &u, &v, &g)) return p;
    }
    for (int it = 0; it < 8; ++it) {
        uint32_t t = 0;
        KlyVec3 q;
        float u, v;
        const TriGrid *g;
        /* after a push, only what is still within the clearance matters */
        if (!push_nearest(pq, p, it ? gap + 1e-4f : gap + 0.03f, &t, &q, &u, &v, &g)) break;
        const uint32_t *ti = &g->tri.data[3 * t];
        /* a shell vertex whose nearest skin is some other surface
         * within its clearance sits in a crease (crotch, armpit,
         * between touching folds): lay it on its own skin point
         * rather than pushing it towards the opposite surface */
        if (bd && bd->kind == 0 && !near_vertex(b, bd->a, ti[0]) && !near_vertex(b, bd->a, ti[1]) &&
            !near_vertex(b, bd->a, ti[2]) && kly_v3_dist(p, q) < gap)
            return kly_v3_add(ps->p[bd->a], kly_v3_scale(ps->n[bd->a], 0.0004f * ps->scale));
        /* smooth normal at the closest point decides inside/outside */
        KlyVec3 n = kly_v3_norm(kly_v3_add(kly_v3_add(kly_v3_scale(ps->n[ti[0]], 1.0f - u - v), kly_v3_scale(ps->n[ti[1]], u)),
                                           kly_v3_scale(ps->n[ti[2]], v)));
        float dist = kly_v3_dist(p, q);
        if (kly_v3_dot(kly_v3_sub(p, q), n) < 0) dist = -dist;
        if (dist >= gap - 1e-6f) break;
        p = kly_v3_add(q, kly_v3_scale(n, gap));
    }
    return p;
}

void push_cache_free(PushCache *c) {
    kly_free(c->prev_p);
    kly_free(c->prev_n);
    kly_free(c->prev_removed);
    kly_free(c->stamp);
    for (uint32_t i = 0; i < c->parts.len; ++i) {
        kly_vec_free(&c->parts.data[i].in);
        kly_vec_free(&c->parts.data[i].out);
    }
    kly_vec_free(&c->parts);
    memset(c, 0, sizeof *c);
}

static uint64_t part_key(const CharPart *p, uint32_t nth) {
    uint64_t k = kly_hash_combine(kly_hash_u64((uint64_t)p->material * 977u + nth), p->p.len);
    k = kly_hash_combine(k, kly_hash_bytes(&p->min_gap, sizeof p->min_gap, 1));
    return kly_hash_combine(k, kly_hash_bytes(p->bind.data, sizeof(CharBind) * p->bind.len, 2));
}

/* Cells (PUSH_CELL metres) around the body vertices that moved since the
 * cached push: a part vertex whose input and previous output are both
 * outside them sees exactly the body it saw last time. */
#define PUSH_CELL 0.08f
#define PUSH_GRID_CELL 0.025f /* nearest-triangle grid of the push (speed only: results are exact) */
/* A bit grid over a box: cells outside it count as dirty. */
typedef struct DirtyGrid {
    KlyVec3 lo;
    int32_t nx, ny, nz;
    uint8_t *bits;
} DirtyGrid;
static void dirty_init(DirtyGrid *d, KlyAabb bb) {
    d->lo = kly_v3_sub(bb.min, kly_v3(0.5f, 0.5f, 0.5f));
    d->nx = (int32_t)((bb.max.x - bb.min.x + 1.0f) / PUSH_CELL) + 1;
    d->ny = (int32_t)((bb.max.y - bb.min.y + 1.0f) / PUSH_CELL) + 1;
    d->nz = (int32_t)((bb.max.z - bb.min.z + 1.0f) / PUSH_CELL) + 1;
    d->bits = kly_calloc((size_t)d->nx * d->ny * d->nz, 1);
}
static int64_t dirty_cell(const DirtyGrid *d, KlyVec3 p) {
    int32_t x = (int32_t)floorf((p.x - d->lo.x) / PUSH_CELL), y = (int32_t)floorf((p.y - d->lo.y) / PUSH_CELL);
    int32_t z = (int32_t)floorf((p.z - d->lo.z) / PUSH_CELL);
    if (x < 0 || y < 0 || z < 0 || x >= d->nx || y >= d->ny || z >= d->nz) return -1;
    return ((int64_t)z * d->ny + y) * d->nx + x;
}
static void dirty_mark(DirtyGrid *d, KlyVec3 p) {
    int64_t c = dirty_cell(d, p);
    if (c >= 0) d->bits[c] = 1;
}
/* Grows the marked set by one cell in every direction (27-neighbourhood),
 * one axis at a time; tmp holds a grid's worth of cells. */
static void dirty_dilate(DirtyGrid *d, uint8_t *tmp) {
    int32_t nx = d->nx, ny = d->ny, nz = d->nz;
    size_t sy = (size_t)nx, sz = (size_t)nx * ny, total = sz * (size_t)nz;
    const size_t stride[3] = { 1, sy, sz };
    const int32_t len[3] = { nx, ny, nz };
    for (int axis = 0; axis < 3; ++axis) {
        memcpy(tmp, d->bits, total);
        size_t st = stride[axis];
        int32_t n = len[axis];
        for (int32_t z = 0; z < nz; ++z)
            for (int32_t y = 0; y < ny; ++y) {
                size_t row = (size_t)z * sz + (size_t)y * sy;
                int32_t c0 = axis == 1 ? y : axis == 2 ? z : 0;
                for (int32_t x = 0; x < nx; ++x) {
                    size_t i = row + (size_t)x;
                    int32_t c = axis == 0 ? x : c0;
                    if (tmp[i]) continue;
                    if ((c > 0 && tmp[i - st]) || (c + 1 < n && tmp[i + st])) d->bits[i] = 1;
                }
            }
    }
}

static bool dirty_has(const DirtyGrid *d, KlyVec3 p) {
    int64_t c = dirty_cell(d, p);
    return c < 0 || d->bits[c];
}

static bool push_nearest(PushQuery *pq, KlyVec3 p, float reach, uint32_t *t, KlyVec3 *q, float *u, float *v, const TriGrid **used) {
    const PushGrids *pg = pq->pg;
    int64_t cell = pg->inner ? dirty_cell(pg->inner, p) : -1;
    /* the region reaches a cell beyond `inner`: enough for the query plus
     * the size of a body triangle */
    if (cell >= 0 && pg->inner->bits[cell] && reach + 0.025f <= PUSH_CELL) {
        *used = &pg->part;
        return grid_nearest_q(&pg->part, pq->stamp, pq->stamp_n, pq->query, p, reach, true, t, q, u, v);
    }
    if (!pg->have_full) {
        pq->need_full = true;
        return false;
    }
    *used = &pg->full;
    return grid_nearest_q(&pg->full, pq->stamp, pq->stamp_n, pq->query, p, reach, true, t, q, u, v);
}

/* The vertices of one push, by part and index, and their results. */
typedef struct PushJob {
    const CharBase *b;
    const CharPose *ps;
    const PushGrids *pg;
    const CharPartVec *parts;
    const uint32_t *part, *index;
    const float *gap0; /* per part */
    KlyVec3 *out;
    uint8_t *defer;
    uint32_t count, chunks;
    uint32_t *stamp, stamp_n, *query;
} PushJob;

static void push_chunk(void *ctx, uint32_t begin, uint32_t end, uint32_t chunk) {
    PushJob *j = ctx;
    KLY_UNUSED(begin);
    KLY_UNUSED(end);
    PushQuery pq = { j->pg, j->stamp + (size_t)chunk * j->stamp_n, j->stamp_n, &j->query[chunk], false };
    /* every chunks-th vertex: neighbours cost alike (a part's shells, its
     * strands), so the chunks do */
    for (uint32_t k = chunk; k < j->count; k += j->chunks) {
        const CharPart *part = &j->parts->data[j->part[k]];
        uint32_t i = j->index[k];
        const CharBind *bd = i < part->bind.len ? &part->bind.data[i] : NULL;
        pq.need_full = false;
        j->out[k] = push_vertex(j->b, j->ps, &pq, bd, j->gap0[j->part[k]], part->p.data[i]);
        j->defer[k] = pq.need_full;
    }
}

#define PUSH_CHUNKS CHAR_PUSH_CHUNKS
static void push_run(PushJob *j, KlyJobSystem *jobs) {
    if (!j->count) return;
    j->chunks = (j->count + 63) / 64;
    if (j->chunks > PUSH_CHUNKS) j->chunks = PUSH_CHUNKS;
    if (!jobs) j->chunks = 1;
    kly_job_parallel_for(jobs, j->chunks, 1, push_chunk, j);
}

/* Pushes every bound part's vertices out of the body to its clearance,
 * against one grid of the posed body shared by all parts (on the job
 * system's threads when there is one: the same bytes as on one). With a
 * cache, vertices far from every body vertex that moved since the last
 * push (and whose own input is unchanged) keep their previous result,
 * which is exactly what recomputing them gives: the push of a vertex only
 * reads the body within its clearance plus a few centimetres. */
void attach_push_out(CharPartVec *parts, const CharPose *ps, const uint8_t *face_removed, PushCache *cache, KlyJobSystem *jobs) {
    const CharBase *b = ps->base;
    bool any = false;
    for (uint32_t i = 0; i < parts->len; ++i) any = any || (parts->data[i].kind == PART_BOUND && parts->data[i].min_gap > 0);
    if (!any) return;
    /* what moved since the cached push */
    bool reuse = cache && cache->prev_p && cache->nv == b->nv && cache->prev_scale == ps->scale &&
                 memcmp(cache->prev_removed, face_removed, b->nf) == 0;
    /* dirty: cells within a cell of a moved vertex (results there are
     * recomputed); region: one cell further, the triangles a partial grid
     * holds, enough for every query made from inside `dirty` */
    DirtyGrid dirty = { 0 }, region = { 0 };
    KlyAabb bb = kly_aabb_empty();
    for (uint32_t v = 0; v < b->nv; ++v) kly_aabb_expand(&bb, ps->p[v]);
    if (reuse) {
        dirty_init(&dirty, bb);
        dirty_init(&region, bb);
        /* per region: any number of moved vertices (a skeletal slider moves
         * a region or two; garments elsewhere keep their exact results) */
        for (uint32_t v = 0; v < b->nv; ++v) {
            if (memcmp(&cache->prev_p[v], &ps->p[v], sizeof(KlyVec3)) == 0 && memcmp(&cache->prev_n[v], &ps->n[v], sizeof(KlyVec3)) == 0)
                continue;
            dirty_mark(&dirty, cache->prev_p[v]);
            dirty_mark(&dirty, ps->p[v]);
        }
        size_t total = (size_t)dirty.nx * dirty.ny * dirty.nz;
        uint8_t *tmp = kly_alloc(total ? total : 1);
        dirty_dilate(&dirty, tmp);
        memcpy(region.bits, dirty.bits, total);
        dirty_dilate(&region, tmp);
        kly_free(tmp);
    }
    /* the vertices to push: those whose cached result doesn't hold */
    uint32_t total_v = 0, nparts = parts->len;
    for (uint32_t pi = 0; pi < nparts; ++pi) total_v += parts->data[pi].p.len;
    uint32_t *todo_part = kly_alloc(sizeof(uint32_t) * (total_v + 1)), *todo_index = kly_alloc(sizeof(uint32_t) * (total_v + 1));
    float *gap0 = kly_calloc(nparts + 1, sizeof(float));
    const PushCacheEntry **old = kly_calloc(nparts + 1, sizeof(*old));
    uint64_t *keys = kly_calloc(nparts + 1, sizeof(uint64_t));
    uint32_t ntodo = 0;
    uint32_t nth[MAT_COUNT] = { 0 };
    for (uint32_t pi = 0; pi < nparts; ++pi) {
        CharPart *part = &parts->data[pi];
        if (part->kind != PART_BOUND || !(part->min_gap > 0)) continue;
        gap0[pi] = part->min_gap * ps->scale;
        keys[pi] = part_key(part, nth[part->material]++);
        if (reuse)
            for (uint32_t i = 0; i < cache->parts.len; ++i)
                if (cache->parts.data[i].key == keys[pi]) old[pi] = &cache->parts.data[i];
        kly_vec_resize(&part->pushed, part->p.len);
        for (uint32_t i = 0; i < part->p.len; ++i) {
            KlyVec3 p = part->p.data[i];
            if (part->weld.len == part->p.len && part->weld.data[i] != i) continue; /* copies at UV seams: their first's */
            if (old[pi] && memcmp(&old[pi]->in.data[i], &p, sizeof p) == 0 && !dirty_has(&dirty, p) &&
                !dirty_has(&dirty, old[pi]->out.data[i]))
                continue;
            todo_part[ntodo] = pi, todo_index[ntodo] = i, ntodo++;
        }
    }
    /* the grids, then the pushes */
    PushGrids pg = { b, ps, face_removed, { 0 }, { 0 }, false, false, reuse ? &dirty : NULL };
    KlyVec3 *res = kly_alloc(sizeof(KlyVec3) * (ntodo + 1));
    uint8_t *defer = kly_alloc(ntodo + 1);
    if (ntodo) {
        if (reuse) {
            /* faces with a vertex in the region, in face order (so ties
             * between equally near triangles break as in the full grid) */
            uint8_t *in = kly_alloc(b->nv ? b->nv : 1);
            for (uint32_t v = 0; v < b->nv; ++v) in[v] = (uint8_t)dirty_has(&region, ps->p[v]);
            uint32_t *fl = kly_alloc(sizeof(uint32_t) * (b->nf ? b->nf : 1)), nfl = 0;
            for (uint32_t f = 0; f < b->nf; ++f) {
                if ((face_removed && face_removed[f]) || (b->ftag[f].flags & FL_ANALYTIC)) continue;
                const uint32_t *qd = &b->quads[4 * f];
                if (in[qd[0]] | in[qd[1]] | in[qd[2]] | in[qd[3]]) fl[nfl++] = f;
            }
            grid_build_faces(&pg.part, b, ps->p, bb, PUSH_GRID_CELL, fl, nfl, jobs);
            pg.have_part = true;
            kly_free(fl);
            kly_free(in);
        } else {
            uint32_t *fl = kly_alloc(sizeof(uint32_t) * (b->nf ? b->nf : 1));
            grid_build_faces(&pg.full, b, ps->p, bb, PUSH_GRID_CELL, fl, push_faces(b, face_removed, fl), jobs);
            kly_free(fl);
            pg.have_full = true;
        }
    }
    /* query stamps per chunk, kept with the cache */
    uint32_t stamp_n = b->nf ? b->nf : 1, local_query[PUSH_CHUNKS] = { 0 };
    uint32_t *stamp = NULL, *query = local_query;
    if (ntodo) {
        if (cache) {
            if (!cache->stamp || cache->stamp_n != stamp_n) {
                kly_free(cache->stamp);
                cache->stamp = kly_calloc((size_t)PUSH_CHUNKS * stamp_n, sizeof(uint32_t));
                cache->stamp_n = stamp_n;
                memset(cache->query, 0, sizeof cache->query);
            }
            stamp = cache->stamp, query = cache->query;
        } else {
            stamp = kly_calloc((size_t)PUSH_CHUNKS * stamp_n, sizeof(uint32_t));
        }
    }
    PushJob job = { b, ps, &pg, parts, todo_part, todo_index, gap0, res, defer, ntodo, 1, stamp, stamp_n, query };
    push_run(&job, jobs);
    /* the vertices whose queries left the partial grid: again, on the full
     * one (built only then) */
    uint32_t ndef = 0;
    for (uint32_t k = 0; k < ntodo; ++k) ndef += defer[k];
    if (ndef) {
        if (!pg.have_full) {
            uint32_t *fl = kly_alloc(sizeof(uint32_t) * (b->nf ? b->nf : 1));
            grid_build_faces(&pg.full, b, ps->p, bb, PUSH_GRID_CELL, fl, push_faces(b, face_removed, fl), jobs);
            kly_free(fl);
        }
        pg.have_full = true;
        uint32_t *dk = kly_alloc(sizeof(uint32_t) * ndef);
        uint32_t *dp = kly_alloc(sizeof(uint32_t) * ndef), *di = kly_alloc(sizeof(uint32_t) * ndef);
        KlyVec3 *dr = kly_alloc(sizeof(KlyVec3) * ndef);
        uint8_t *dd = kly_alloc(ndef);
        uint32_t n = 0;
        for (uint32_t k = 0; k < ntodo; ++k)
            if (defer[k]) dk[n] = k, dp[n] = todo_part[k], di[n] = todo_index[k], n++;
        PushJob j2 = { b, ps, &pg, parts, dp, di, gap0, dr, dd, ndef, 1, stamp, stamp_n, query };
        push_run(&j2, jobs);
        for (uint32_t k = 0; k < ndef; ++k) res[dk[k]] = dr[k];
        kly_free(dk);
        kly_free(dp);
        kly_free(di);
        kly_free(dr);
        kly_free(dd);
    }
    if (!cache) kly_free(stamp);
    /* results in part order */
    KlyVec(PushCacheEntry) next = { 0 };
    uint32_t k = 0;
    for (uint32_t pi = 0; pi < nparts; ++pi) {
        CharPart *part = &parts->data[pi];
        if (part->kind != PART_BOUND || !(part->min_gap > 0)) continue;
        PushCacheEntry e = { keys[pi], { 0 }, { 0 } };
        if (cache) {
            kly_vec_resize(&e.in, part->p.len);
            memcpy(e.in.data, part->p.data, sizeof(KlyVec3) * part->p.len);
        }
        bool moved = false;
        for (uint32_t i = 0; i < part->p.len; ++i) {
            KlyVec3 p = part->p.data[i], r;
            if (part->weld.len == part->p.len && part->weld.data[i] != i) r = part->p.data[part->weld.data[i]]; /* a copy: its first's push */
            else if (k < ntodo && todo_part[k] == pi && todo_index[k] == i) r = res[k++];
            else r = old[pi]->out.data[i];
            part->pushed.data[i] = memcmp(&r, &p, sizeof p) != 0;
            moved = moved || part->pushed.data[i];
            part->p.data[i] = r;
        }
        if (cache) {
            kly_vec_resize(&e.out, part->p.len);
            memcpy(e.out.data, part->p.data, sizeof(KlyVec3) * part->p.len);
        }
        if (moved) part_normals(part);
        if (cache) kly_vec_push(&next, e);
    }
    if (pg.have_part) grid_free(&pg.part);
    if (pg.have_full) grid_free(&pg.full);
    kly_free(dirty.bits);
    kly_free(region.bits);
    kly_free(res);
    kly_free(defer);
    kly_free(todo_part);
    kly_free(todo_index);
    kly_free(gap0);
    kly_free(old);
    kly_free(keys);
    if (cache) {
        for (uint32_t i = 0; i < cache->parts.len; ++i) {
            kly_vec_free(&cache->parts.data[i].in);
            kly_vec_free(&cache->parts.data[i].out);
        }
        kly_vec_free(&cache->parts);
        cache->parts.data = next.data, cache->parts.len = next.len, cache->parts.cap = next.cap;
        if (cache->nv != b->nv || !cache->prev_p) {
            kly_free(cache->prev_p);
            kly_free(cache->prev_n);
            kly_free(cache->prev_removed);
            cache->prev_p = kly_alloc(sizeof(KlyVec3) * b->nv);
            cache->prev_n = kly_alloc(sizeof(KlyVec3) * b->nv);
            cache->prev_removed = kly_alloc(b->nf ? b->nf : 1);
            cache->nv = b->nv;
        }
        memcpy(cache->prev_p, ps->p, sizeof(KlyVec3) * b->nv);
        memcpy(cache->prev_n, ps->n, sizeof(KlyVec3) * b->nv);
        memcpy(cache->prev_removed, face_removed, b->nf);
        cache->prev_scale = ps->scale;
    }
}

/* Pushes only the listed vertices (part, index) of `parts` out of the
 * body, into out (the parts unchanged): what attach_push_out gives those
 * vertices, against the full body grid. */
void attach_push_listed(const CharPartVec *parts, const CharPose *ps, const uint8_t *face_removed, const uint32_t *part,
                        const uint32_t *index, uint32_t n, KlyVec3 *out, KlyJobSystem *jobs) {
    const CharBase *b = ps->base;
    if (!n) return;
    float *gap0 = kly_calloc(parts->len + 1, sizeof(float));
    for (uint32_t pi = 0; pi < parts->len; ++pi)
        if (parts->data[pi].kind == PART_BOUND && parts->data[pi].min_gap > 0) gap0[pi] = parts->data[pi].min_gap * ps->scale;
    /* the faces near the listed vertices only (every query they make stays
     * within twice the clearance and the search reach of where they start:
     * the same triangles, in face order, as the whole body's grid finds) */
    float reach = 0;
    KlyAabb box = kly_aabb_empty();
    for (uint32_t k = 0; k < n; ++k) {
        reach = fmaxf(reach, gap0[part[k]]);
        kly_aabb_expand(&box, parts->data[part[k]].p.data[index[k]]);
    }
    float m = 2.0f * (2.0f * reach + 0.03f * fmaxf(ps->scale, 1.0f)) + 2.0f * PUSH_GRID_CELL;
    box.min = kly_v3_sub(box.min, kly_v3(m, m, m)), box.max = kly_v3_add(box.max, kly_v3(m, m, m));
    PushGrids pg = { b, ps, face_removed, { 0 }, { 0 }, false, true, NULL };
    grid_init(&pg.full, ps->p, box, PUSH_GRID_CELL);
    for (uint32_t f = 0; f < b->nf; ++f) {
        if ((face_removed && face_removed[f]) || (b->ftag[f].flags & FL_ANALYTIC)) continue;
        const uint32_t *q = &b->quads[4 * f];
        KlyVec3 lo = kly_v3_min(kly_v3_min(ps->p[q[0]], ps->p[q[1]]), kly_v3_min(ps->p[q[2]], ps->p[q[3]]));
        KlyVec3 hi = kly_v3_max(kly_v3_max(ps->p[q[0]], ps->p[q[1]]), kly_v3_max(ps->p[q[2]], ps->p[q[3]]));
        if (hi.x < box.min.x || hi.y < box.min.y || hi.z < box.min.z || lo.x > box.max.x || lo.y > box.max.y || lo.z > box.max.z) continue;
        grid_add(&pg.full, q[0], q[1], q[2], q[3]);
    }
    grid_finish(&pg.full);
    uint32_t stamp_n = b->nf ? b->nf : 1, query[PUSH_CHUNKS] = { 0 };
    uint32_t *stamp = kly_calloc((size_t)PUSH_CHUNKS * stamp_n, sizeof(uint32_t));
    uint8_t *defer = kly_alloc(n);
    PushJob job = { b, ps, &pg, parts, part, index, gap0, out, defer, n, 1, stamp, stamp_n, query };
    push_run(&job, jobs);
    grid_free(&pg.full);
    kly_free(stamp);
    kly_free(defer);
    kly_free(gap0);
}

void attach_push_under(const KlyVec3 *wp, const uint32_t *wtri, uint32_t nwtri, KlyVec3 *p, const KlyVec3 *dir, uint32_t n, float gap,
                       float reach, uint8_t *moved) {
    if (moved) memset(moved, 0, n);
    if (!n || !nwtri || !(gap > 0)) return;
    KlyAabb bb = kly_aabb_empty();
    for (uint32_t i = 0; i < 3 * nwtri; ++i) kly_aabb_expand(&bb, wp[wtri[i]]);
    /* (each triangle a quad with its last corner twice: the grid's second
     * triangle of it is degenerate and never nearer than the first) */
    TriGrid g;
    grid_init(&g, wp, bb, PUSH_GRID_CELL);
    for (uint32_t t = 0; t < nwtri; ++t) grid_add(&g, wtri[3 * t], wtri[3 * t + 1], wtri[3 * t + 2], wtri[3 * t + 2]);
    grid_finish(&g);
    for (uint32_t i = 0; i < n; ++i) {
        KlyVec3 x = p[i];
        for (int it = 0; it < 4; ++it) {
            uint32_t t = 0;
            KlyVec3 q;
            float u, v;
            if (!grid_nearest_q(&g, g.stamp, g.tri.len / 6, &g.query, x, it ? gap + 1e-4f : reach, true, &t, &q, &u, &v)) break;
            const uint32_t *ti = &g.tri.data[3 * (t & ~1u)];
            KlyVec3 fn = kly_v3_cross(kly_v3_sub(wp[ti[1]], wp[ti[0]]), kly_v3_sub(wp[ti[2]], wp[ti[0]]));
            float fl = kly_v3_len(fn);
            if (!(fl > 1e-12f)) break;
            fn = kly_v3_scale(fn, 1.0f / fl);
            float facing = kly_v3_dot(fn, dir[i]);
            if (facing < 0) fn = kly_v3_scale(fn, -1.0f), facing = -facing;
            if (facing < 0.5f) break;
            KlyVec3 d = kly_v3_sub(x, q);
            float s = kly_v3_dot(d, fn), dl = kly_v3_len(d);
            if (dl > 1e-7f && fabsf(s) < 0.9f * dl) break; /* past the surface's edge */
            if (s <= -gap + 1e-6f) break;
            x = kly_v3_sub(q, kly_v3_scale(fn, gap));
        }
        if (moved) moved[i] = memcmp(&x, &p[i], sizeof x) != 0;
        p[i] = x;
    }
    grid_free(&g);
}

KlyVec3 attach_bind_dir(const CharPose *ps, const CharBind *bd) {
    uint32_t nv = ps->base->nv;
    if (bd->kind == BIND_TRIANGLE && bd->a < nv && bd->b < nv && bd->c < nv)
        return kly_v3_norm(kly_v3_add(kly_v3_add(ps->n[bd->a], ps->n[bd->b]), ps->n[bd->c]));
    return bd->a < nv ? ps->n[bd->a] : kly_v3(0, 0, 0);
}

/* ---- shells from template faces ---- */

/* Primitive groups of the limb or region a face belongs to. */
static uint32_t part_family(int part) {
    switch (part) {
    case G_ARM_L: case G_HAND_L: case G_THUMB_L: case G_INDEX_L: case G_MIDDLE_L: case G_RING_L: case G_PINKY_L:
        return GB(G_ARM_L) | GB(G_HAND_L) | GB(G_THUMB_L) | GB(G_INDEX_L) | GB(G_MIDDLE_L) | GB(G_RING_L) | GB(G_PINKY_L);
    case G_ARM_R: case G_HAND_R: case G_THUMB_R: case G_INDEX_R: case G_MIDDLE_R: case G_RING_R: case G_PINKY_R:
        return GB(G_ARM_R) | GB(G_HAND_R) | GB(G_THUMB_R) | GB(G_INDEX_R) | GB(G_MIDDLE_R) | GB(G_RING_R) | GB(G_PINKY_R);
    case G_LEG_L: case G_FOOT_L: return GB(G_LEG_L) | GB(G_FOOT_L);
    case G_LEG_R: case G_FOOT_R: return GB(G_LEG_R) | GB(G_FOOT_R);
    case G_HEAD: case G_NOSE: case G_EAR_L: case G_EAR_R: return GB(G_HEAD) | GB(G_NOSE) | GB(G_EAR_L) | GB(G_EAR_R);
    default: return GB(part);
    }
}

/* Inside-ness of a template vertex as seen from a face (> 0 inside). */
typedef float (*VertField)(const CharBase *b, uint32_t f, KlyVec3 p, const void *ctx);
typedef float (*OffsetFn)(const CharBase *b, uint32_t v, KlyVec3 p, int depth, const void *ctx);

/* Copies the template faces touching the field's inside as a shell. Corners
 * outside are slid along their face edges onto the field's zero crossing,
 * so hems follow the field smoothly instead of the face grid; those
 * vertices bind to the nearest triangle, the rest to their own vertex.
 * `depth` passed to the offset is the ring distance from the hem. */
static void shell(const CharBase *b, CharAttach *a, VertField field, OffsetFn off, const void *ctx) {
    uint8_t *sel = kly_calloc(b->nf, 1);
    float *fv = kly_alloc(sizeof(float) * 4 * b->nf);
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (b->ftag[f].flags & FL_ANALYTIC) continue;
        float best = -1e9f;
        for (int k = 0; k < 4; ++k) {
            fv[4 * f + k] = field(b, f, b->v0[b->quads[4 * f + k]], ctx);
            best = fmaxf(best, fv[4 * f + k]);
        }
        sel[f] = best > 0;
    }
    /* hem vertices: outside corners of selected faces, moved to the crossings */
    KlyVec3 *acc = kly_calloc(b->nv, sizeof(KlyVec3));
    uint32_t *cnt = kly_calloc(b->nv, sizeof(uint32_t));
    uint8_t *inside = kly_calloc(b->nv, 1);
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (!sel[f]) continue;
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k];
            float fk = fv[4 * f + k];
            if (fk > 0) {
                inside[v] = 1;
                continue;
            }
            KlyVec3 sum = kly_v3(0, 0, 0);
            int n = 0;
            for (int d = 1; d <= 3; ++d) {
                int o = (k + d) % 4;
                if (d == 2 && n) break; /* the diagonal only when no edge neighbour is inside */
                float fo = fv[4 * f + o];
                if (fo <= 0) continue;
                float t = fk / (fk - fo);
                t = cm_clamp(t, 0.0f, 0.98f);
                sum = kly_v3_add(sum, kly_v3_lerp(b->v0[v], b->v0[b->quads[4 * f + o]], t));
                n++;
            }
            if (n) {
                acc[v] = kly_v3_add(acc[v], kly_v3_scale(sum, 1.0f / (float)n));
                cnt[v]++;
            }
        }
    }
    /* ring distance from the hem through selected faces */
    int32_t *depth = kly_alloc(sizeof(int32_t) * b->nv);
    KlyVec(uint32_t) front = { 0 };
    for (uint32_t v = 0; v < b->nv; ++v) {
        depth[v] = -1;
        if (cnt[v] && !inside[v]) {
            depth[v] = 0;
            kly_vec_push(&front, v);
        }
    }
    for (int d = 1; d < 64 && front.len; ++d) {
        KlyVec(uint32_t) next = { 0 };
        for (uint32_t i = 0; i < front.len; ++i) {
            uint32_t v = front.data[i];
            for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
                uint32_t f = b->vf_list[k];
                if (!sel[f]) continue;
                for (int c = 0; c < 4; ++c) {
                    uint32_t u = b->quads[4 * f + c];
                    if (depth[u] < 0) {
                        depth[u] = d;
                        kly_vec_push(&next, u);
                    }
                }
            }
        }
        kly_vec_free(&front);
        front.data = next.data, front.len = next.len, front.cap = next.cap;
    }
    kly_vec_free(&front);
    KlyVec3 *n = kly_alloc(sizeof(KlyVec3) * b->nv);
    char_vertex_normals(b->nv, b->v0, b->nf, b->quads, n);
    /* the breasts' skin (what the cup's macro targets move): a fuller
     * chest hangs over the skin below it, a crease the template doesn't
     * show, so the push-out checks those vertices in full at bake time */
    uint8_t *bust = kly_calloc(b->nv, 1);
    for (uint32_t t = b->nt; t < b->nt + b->nt_anatomy; ++t) {
        const CharTarget *tg = &b->targets[t];
        if (tg->kind != TK_ANATOMY_MACRO || tg->macro[MACRO_CUP] == MACRO_ANY) continue;
        for (uint32_t k = 0; k < tg->nb; ++k)
            if (kly_v3_len2(b->t_d.data[tg->first + k]) > 1e-6f) bust[b->t_idx.data[tg->first + k]] = 1;
    }
    /* one vertex per corner of the atlas (render vertex): a template
     * vertex on a UV seam gets a copy per side, the same in everything but
     * its UV (and sharing its normal: weld) */
    uint32_t *remap = kly_alloc(sizeof(uint32_t) * b->nv), *rremap = kly_alloc(sizeof(uint32_t) * (b->nr ? b->nr : 1));
    for (uint32_t v = 0; v < b->nv; ++v) remap[v] = UINT32_MAX;
    for (uint32_t r = 0; r < b->nr; ++r) rremap[r] = UINT32_MAX;
    for (uint32_t f = 0; f < b->nf; ++f) {
        if (!sel[f]) continue;
        uint32_t id[4];
        for (int k = 0; k < 4; ++k) {
            uint32_t v = b->quads[4 * f + k], rv = b->corner_r[4 * f + k];
            if (rremap[rv] != UINT32_MAX) {
                id[k] = rremap[rv];
                continue;
            }
            if (remap[v] != UINT32_MAX) {
                uint32_t first = remap[v];
                rremap[rv] = a->p.len;
                kly_vec_push(&a->p, a->p.data[first]);
                kly_vec_push(&a->uv, b->r_uv[rv]);
                kly_vec_push(&a->bind, a->bind.data[first]);
                kly_vec_push(&a->weld, first);
                id[k] = rremap[rv];
                continue;
            }
            {
                bool hem = !inside[v];
                KlyVec3 p = hem && cnt[v] ? kly_v3_scale(acc[v], 1.0f / (float)cnt[v]) : b->v0[v];
                float h = off(b, v, p, depth[v] < 0 ? 64 : depth[v], ctx);
                /* creases (crotch, under the chest, armpits): where the offset
                 * point would come closer to another surface than the offset,
                 * shrink it, and remember by how much for the push-out */
                float crease = 1.0f;
                for (int step = 0; step < 6; ++step) {
                    float t = 1.0f - 0.2f * (float)step;
                    float d = field_sdf(b->field0, kly_v3_add(p, kly_v3_scale(n[v], h * t)), 0xffffffffu);
                    crease = t;
                    if (d >= 0.6f * h * t) break;
                }
                h *= crease;
                remap[v] = rremap[rv] = a->p.len;
                kly_vec_push(&a->weld, a->p.len);
                kly_vec_push(&a->p, kly_v3_add(p, kly_v3_scale(n[v], h)));
                /* UVs follow the body's */
                kly_vec_push(&a->uv, b->r_uv[rv]);
                CharBind bd = { 0 };
                bd.kind = hem ? 1u : 0u; /* hem vertices bind to the nearest triangle */
                /* off.y: clearance factor; off.z: 1 where another body region
                 * is near enough to reach this vertex (checked at bake time),
                 * 2 on the breasts' skin (always checked: pushed out of the
                 * skin wherever it is inside it) */
                /* (the other regions' faces: open pieces of the skin, so
                 * how far from them, whichever side) */
                bool others = field_near(b->field0, kly_v3_add(p, kly_v3_scale(n[v], h)), 0xffffffffu & ~part_family(b->ftag[f].part), 0.035f);
                bd.a = v, bd.off = kly_v3(h, crease, bust[v] ? 2.0f : others ? 1.0f : 0.0f);
                kly_vec_push(&a->bind, bd);
            }
            id[k] = remap[v];
        }
        kly_vec_push(&a->tri, id[0]);
        kly_vec_push(&a->tri, id[1]);
        kly_vec_push(&a->tri, id[2]);
        kly_vec_push(&a->tri, id[0]);
        kly_vec_push(&a->tri, id[2]);
        kly_vec_push(&a->tri, id[3]);
        kly_vec_push(&a->tri_face, f);
        kly_vec_push(&a->tri_face, f);
    }
    kly_free(remap);
    kly_free(rremap);
    kly_free(n);
    kly_free(bust);
    kly_free(depth);
    kly_free(acc);
    kly_free(cnt);
    kly_free(inside);
    kly_free(fv);
    kly_free(sel);
}

/* ---- hair ---- */

/* The cap reaches this far past the hairline: its edge is feathered by
 * the scalp's density map (hair_vol_density, the texture's alpha), so it
 * never ends in a hard line. */
#define HAIR_CAP_REACH 0.009f

static float scalp_field(const CharBase *b, uint32_t f, KlyVec3 p, const void *ctx) {
    const HairVol *h = ctx;
    if (b->ftag[f].part != G_HEAD) return -1;
    if (b->ftag[f].flags & (FL_LID_UPPER | FL_LID_LOWER | FL_LIP_UPPER | FL_LIP_LOWER)) return -1;
    float v = p.y - (hair_vol_hairline(h, p) - HAIR_CAP_REACH);
    /* keep the ears clear */
    if (p.y < h->bd->land[L_EAR_L].y + 0.030f)
        for (int s = 0; s < 2; ++s) v = fminf(v, kly_v3_dist(p, h->bd->land[s ? L_EAR_R : L_EAR_L]) - 0.026f);
    return v;
}

static float scalp_off(const CharBase *b, uint32_t v, KlyVec3 p, int depth, const void *ctx) {
    const HairVol *h = ctx;
    float taper_rings = h->style == KLY_CHAR_HAIR_CURLY ? 4.0f : h->style == KLY_CHAR_HAIR_COILY ? 6.0f : 3.0f;
    float taper = cm_smoothstep(0.0f, taper_rings, (float)depth);
    KLY_UNUSED(b);
    KLY_UNUSED(v);
    /* (under a sculpted mass the cap lies close on the scalp, well under
     * the mass's least height) */
    return (hair_sculpted(h->style) ? 0.0005f : 0.0012f) + hair_vol_cap(h, p) * taper;
}

bool attach_hair(const CharBase *b, const KlyCharHair *h, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = MAT_HAIR;
    /* (under a sculpted mass the cap lies 0.5 mm over the scalp, hidden
     * but at the parting and the hairline: kept off the skin, but not so
     * far that every vertex of it reads as sitting in a crease, which
     * live shapes' refinement pushes out again target by target) */
    out->min_gap = hair_sculpted(h->style) ? 0.0002f : 0.0015f;
    if (h->style == KLY_CHAR_HAIR_BALD || h->style == KLY_CHAR_HAIR_BUZZ) return false;
    HairVol vol;
    hair_vol_init(&vol, &b->rest0, b->field0, h);
    shell(b, out, scalp_field, scalp_off, &vol);
    /* long hair, locs, braids and ponytails: the strand rig (char_hair.c)
     * on top of the cap; the scalp's own braids, knots, buns and puffs on
     * it (char_locks.c) */
    hair_scalp_extras(b, &vol, out);
    attach_bind(b, out, GB(G_HEAD) | GB(G_NECK) | GB(G_TORSO) | GB(G_ARM_L) | GB(G_ARM_R));
    return out->p.len > 0;
}

/* ---- facial hair ---- */

typedef struct FacialCtx {
    const CharRest *bd;
    int kind;
} FacialCtx;

static float box3(float a, float b, float c, float d) { return fminf(fminf(a, b), fminf(c, d)); }

float char_beard_region(const CharRest *bd, KlyVec3 c, int kind, bool neck) {
    KlyVec3 m = bd->land[L_MOUTH], tip = bd->land[L_NOSE_TIP], ear = bd->land[L_EAR_L];
    float hw = bd->land[L_MOUTH_L].x;
    float ax = fabsf(c.x);
    /* a moustache's region: along its curve (char_locks.c's masses), from
     * the philtrum out over the upper lip and down past the corner */
    float mustache;
    {
        const float px[4] = { 0.002f, 0.55f * hw, hw + 0.003f, hw + 0.006f }, py[4] = { 0.0150f, 0.0125f, 0.005f, -0.006f };
        float d = 1.0f;
        for (int k = 0; k < 3; ++k) {
            float ex = px[k + 1] - px[k], ey = py[k + 1] - py[k], qx = ax - px[k], qy = (c.y - m.y) - py[k];
            float t = cm_saturate((qx * ex + qy * ey) / (ex * ex + ey * ey));
            float dx = qx - t * ex, dy = qy - t * ey;
            d = fminf(d, sqrtf(dx * dx + dy * dy));
        }
        mustache = fminf(0.0065f - d, c.z - (m.z - 0.03f));
    }
    float goatee = box3((m.y - 0.007f) - c.y, 0.022f - ax, c.z - (m.z - 0.05f), c.y - (bd->land[L_CHIN].y - 0.03f));
    if (kind == KLY_CHAR_FACIAL_MUSTACHE) return neck ? -1.0f : mustache;
    if (kind == KLY_CHAR_FACIAL_GOATEE) return neck ? -1.0f : fmaxf(goatee, fminf(mustache, hw + 0.004f - ax));
    if (neck) return kind == KLY_CHAR_FACIAL_FULL_BEARD ? fminf(c.z + 0.005f, c.y - (bd->joint[J_HEAD].y - 0.045f)) : -1.0f;
    /* cheeks and jaw below a line from the nose to just under the ear */
    float side = cm_saturate((ax - 0.02f) / 0.05f);
    float limit = cm_lerp(tip.y - 0.012f, ear.y - 0.012f, side);
    return fminf(limit - c.y, c.z - (ear.z + 0.006f));
}

float char_beard_field(const CharRest *bd, KlyVec3 c, int kind, bool neck) {
    float f = char_beard_region(bd, c, kind, neck);
    if (neck) return f;
    /* not on the lips: an ellipse just round them (the sculpted mass
     * measures its own clearance from the lips' mesh) */
    KlyVec3 m = bd->land[L_MOUTH];
    float hw = bd->land[L_MOUTH_L].x + 0.002f, dy = c.y - m.y, hh = dy > 0 ? 0.0098f : 0.0108f;
    float ell = (c.x / hw) * (c.x / hw) + (dy / hh) * (dy / hh);
    float lips = c.z > m.z - 0.015f ? (sqrtf(ell) - 1.0f) * 0.008f : 1.0f; /* negative on the lips (as the skin paints them) */
    return fminf(f, lips);
}

static float facial_field(const CharBase *b, uint32_t f, KlyVec3 c, const void *ctx) {
    const FacialCtx *fc = ctx;
    uint8_t part = b->ftag[f].part;
    /* (the template's lip faces reach past the lips as they are painted:
     * the field's ellipse keeps the lips clear) */
    if (b->ftag[f].flags & (FL_LID_UPPER | FL_LID_LOWER | FL_ANALYTIC)) return -1;
    if (part == G_HEAD) return char_beard_field(fc->bd, c, fc->kind, false);
    if (part == G_NECK) return char_beard_field(fc->bd, c, fc->kind, true);
    return -1;
}

static float facial_off(const CharBase *b, uint32_t v, KlyVec3 p, int depth, const void *ctx) {
    const FacialCtx *fc = ctx;
    /* the skin's tint and the feathered edge under the sculpted mass
     * (char_beard.c), close on the skin */
    KLY_UNUSED(fc);
    KLY_UNUSED(b);
    KLY_UNUSED(v);
    KLY_UNUSED(p);
    return 0.0005f + 0.0002f * cm_smoothstep(0.0f, 2.5f, (float)depth);
}

bool attach_facial_hair(const CharBase *b, int facial, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = MAT_HAIR;
    out->min_gap = 0.0002f; /* (close under the mass, as the hair cap) */
    if (facial == KLY_CHAR_FACIAL_NONE || facial == KLY_CHAR_FACIAL_STUBBLE) return false;
    FacialCtx ctx = { &b->rest0, facial };
    shell(b, out, facial_field, facial_off, &ctx);
    attach_bind(b, out, GB(G_HEAD) | GB(G_NECK));
    return out->p.len > 0;
}

/* ---- garments ---- */

typedef struct GarmentCtx {
    const CharRest *bd;
    KlyCharGarmentKind kind;
    float off;
} GarmentCtx;

static float garment_field(const CharBase *b, uint32_t f, KlyVec3 c, const void *ctx) {
    const GarmentCtx *g = ctx;
    return char_garment_field(g->bd, g->kind, b->ftag[f].part, c);
}

float char_garment_field(const CharRest *bd, KlyCharGarmentKind kind, int part, KlyVec3 c) {
    float hips = bd->joint[J_HIPS].y, waist = bd->joint[J_SPINE].y, chest = bd->joint[J_SPINE2].y, neck = bd->joint[J_NECK].y;
    float pub = bd->land[L_PUBIS].y, upleg = bd->joint[J_UPLEG_L].y, knee = bd->joint[J_LEG_L].y, ankle = bd->joint[J_FOOT_L].y;
    bool torso = part == G_TORSO, arm = part == G_ARM_L || part == G_ARM_R;
    bool leg = part == G_LEG_L || part == G_LEG_R, foot = part == G_FOOT_L || part == G_FOOT_R;
    /* neckline: a scoop at the front */
    float scoop = c.z > 0 ? 0.035f * cm_saturate(1.0f - fabsf(c.x) / 0.08f) : 0.0f;
    float necklimit = (neck - 0.035f - scoop) - c.y;
    /* along the arm from the shoulder, in units of the arm's length */
    int o = c.x >= 0 ? 0 : J_SIDE_OFFSET;
    KlyVec3 sh = bd->joint[J_ARM_L + o], wr = bd->joint[J_HAND_L + o];
    float alen = kly_v3_dist(sh, wr), along = kly_v3_dot(kly_v3_sub(c, sh), kly_v3_scale(kly_v3_sub(wr, sh), 1.0f / alen)) / alen;
    switch (kind) {
    case KLY_CHAR_GARMENT_BRIEFS:
        if (torso) return fminf(hips + 0.005f - c.y, c.y - (pub - 0.08f));
        if (leg) return c.y - (upleg - 0.055f);
        return -1;
    case KLY_CHAR_GARMENT_TOP: return torso ? fminf(c.y - (chest - 0.075f), chest + 0.065f - c.y) : -1;
    case KLY_CHAR_GARMENT_TSHIRT:
        if (torso) return fminf(c.y - (hips - 0.02f), necklimit);
        if (arm) return 0.30f - along;
        return -1;
    case KLY_CHAR_GARMENT_LONGSLEEVE:
    case KLY_CHAR_GARMENT_COAT:
        if (torso) return fminf(c.y - (hips - (kind == KLY_CHAR_GARMENT_COAT ? 0.05f : 0.02f)), necklimit);
        if (arm) return 0.985f - along;
        return -1;
    case KLY_CHAR_GARMENT_SHORTS:
        if (torso) return waist - c.y;
        if (leg) return c.y - (knee + 0.13f);
        return -1;
    case KLY_CHAR_GARMENT_PANTS:
        if (torso) return waist - c.y;
        if (leg) return c.y - (ankle + 0.035f);
        return -1;
    case KLY_CHAR_GARMENT_SKIRT: return torso ? fminf(waist + 0.01f - c.y, c.y - (hips - 0.04f)) : -1;
    case KLY_CHAR_GARMENT_SHOES:
        if (foot) return 1;
        if (leg) return (ankle + 0.03f) - c.y;
        return -1;
    default: return -1;
    }
}

static float garment_off(const CharBase *b, uint32_t v, KlyVec3 p, int depth, const void *ctx) {
    const GarmentCtx *g = ctx;
    KLY_UNUSED(b);
    KLY_UNUSED(v);
    KLY_UNUSED(p);
    KLY_UNUSED(depth);
    return g->off;
}

/* Silhouette distance from an axis point along a direction (from outside in). */
static float outer_extent(const CharField *fd, KlyVec3 c, KlyVec3 d, uint32_t mask) {
    /* in 2 mm steps from 40 cm; the field's distance is exact, so the
     * steps it says are outside are skipped */
    for (int i = 0; i < 200;) {
        float t = 0.40f - 0.002f * (float)i;
        float s = field_sdf(fd, kly_v3_add(c, kly_v3_scale(d, t)), mask);
        if (s <= 0.0f) return t;
        i += KLY_MAX(1, (int)(s / 0.002f));
    }
    return 0.05f;
}

/* A flared skirt surface from y0 down to y1. */
static void flare(const CharField *fd, CharAttach *a, int which, float y0, float y1, float gap, float flare_amount) {
    enum { SEG = 32, RINGS = 9 };
    uint32_t mask = GB(G_TORSO) | GB(G_LEG_L) | GB(G_LEG_R) | GB(G_ARM_L) | GB(G_ARM_R) | GB(G_HAND_L) | GB(G_HAND_R);
    uint32_t base = a->p.len;
    float rmax[SEG];
    for (int s = 0; s < SEG; ++s) rmax[s] = 0;
    for (int r = 0; r < RINGS; ++r) {
        float t = (float)r / (float)(RINGS - 1), y = cm_lerp(y0, y1, t);
        for (int s = 0; s < SEG; ++s) {
            float a2 = 2.0f * KLY_PI * (float)s / (float)SEG;
            KlyVec3 d = kly_v3(cm_sin(a2), 0, cm_cos(a2));
            /* hands hang beside the hips: ignore them below the hips */
            float e = outer_extent(fd, kly_v3(0, y, -0.012f), d, r == 0 ? mask : (mask & ~(GB(G_ARM_L) | GB(G_ARM_R) | GB(G_HAND_L) | GB(G_HAND_R))));
            if (e > 0.30f) e = rmax[s];
            /* a skirt never narrows below its widest point */
            rmax[s] = fmaxf(rmax[s], e);
            float rr = rmax[s] + gap + flare_amount * t * t;
            kly_vec_push(&a->weld, a->p.len);
            kly_vec_push(&a->p, kly_v3(d.x * rr, y, -0.012f + d.z * rr));
            /* the UVs run front to back on either side (mirrored: the ring closes
             * without a seam), in the atlas strip of this flare */
            KlyVec2 uv;
            char_flare_uv(which, 1.0f - fabsf(2.0f * (float)s / (float)SEG - 1.0f), t, &uv);
            kly_vec_push(&a->uv, uv);
            CharBind bdg = { 0 };
            bdg.kind = 1;
            kly_vec_push(&a->bind, bdg);
        }
    }
    for (int r = 0; r + 1 < RINGS; ++r)
        for (int s = 0; s < SEG; ++s) {
            uint32_t p0 = base + (uint32_t)(r * SEG + s), p1 = base + (uint32_t)(r * SEG + (s + 1) % SEG);
            uint32_t p2 = p0 + SEG, p3 = p1 + SEG;
            kly_vec_push(&a->tri, p0);
            kly_vec_push(&a->tri, p2);
            kly_vec_push(&a->tri, p3);
            kly_vec_push(&a->tri, p0);
            kly_vec_push(&a->tri, p3);
            kly_vec_push(&a->tri, p1);
            kly_vec_push(&a->tri_face, UINT32_MAX);
            kly_vec_push(&a->tri_face, UINT32_MAX);
        }
}

#define SHOE_BINS 48
/* A shoe's toe box: sections across the foot from s0 (step apart), each
 * a rounded box from its lateral extent (ext[0] .. ext[1]) and top
 * (ext[2]) down to the sole, closing round from sc to s_end. */
typedef struct {
    KlyVec3 heel, ax, lat;
    float s0, step, sole, sc, s_end;
    float (*ext)[SHOE_BINS];
} ShoeBox;

/* The box's surface at q's place along the foot, at q's angle round it. */
static KlyVec3 shoe_box_at(const ShoeBox *bx, KlyVec3 q) {
    KlyVec3 r = kly_v3_sub(q, bx->heel);
    float s = kly_v3_dot(r, bx->ax), x = kly_v3_dot(r, bx->lat);
    float f = cm_clamp((s - bx->s0) / bx->step - 0.5f, 0.0f, (float)(SHOE_BINS - 1));
    int k = KLY_MIN((int)f, SHOE_BINS - 2);
    float u = f - (float)k, e[3];
    for (int c = 0; c < 3; ++c) e[c] = bx->ext[c][k] + (bx->ext[c][k + 1] - bx->ext[c][k]) * u;
    float g = 1.0f;
    if (s > bx->sc) {
        float t = cm_saturate((s - bx->sc) / (bx->s_end - bx->sc));
        g = fmaxf(sqrtf(fmaxf(1.0f - t * t, 0.0f)), 0.2f);
    }
    float cx = 0.5f * (e[0] + e[1]), hx = fmaxf(0.5f * (e[1] - e[0]), 1e-3f) * g;
    /* (its middle the section's: the end closes down onto the sole) */
    float hy = fmaxf(0.5f * (e[2] - bx->sole), 1e-3f) * g, cy = bx->sole + hy;
    float th = atan2f((q.y - cy) / hy, (x - cx) / hx);
    /* the rounded box: |x|^3 + |y|^3 = 1 */
    float c = cm_cos(th), sn = cm_sin(th);
    float nx = cx + hx * copysignf(cbrtf(c * c), c), ny = cy + hy * copysignf(cbrtf(sn * sn), sn);
    return kly_v3_add(kly_v3_add(bx->heel, kly_v3_scale(bx->ax, s)), kly_v3_add(kly_v3_scale(bx->lat, nx), kly_v3(0, ny - bx->heel.y, 0)));
}

/* A shoe bridges the toes: over the front of the foot (from just behind
 * the ball) each section across the foot becomes a rounded box (a
 * superellipse) spanning the section's skin, its width, height and middle
 * smoothed along the foot, so the toes are one toe cap and the cap's end
 * rounds over the longest toe; the lowest skin is held on one flat sole.
 * Moved vertices bind to the nearest foot triangle. */
static void shoe_fill(const CharBase *b, CharAttach *a) {
    uint32_t n = a->p.len;
    if (!n) return;
    const CharRest *bd = &b->rest0;
    KlyVec3 *p = a->p.data, *p0 = kly_alloc(sizeof(KlyVec3) * n);
    memcpy(p0, p, sizeof(KlyVec3) * n);
    int32_t *side = kly_alloc(sizeof(int32_t) * n);
    for (uint32_t i = 0; i < n; ++i) {
        const CharBind *bi = &a->bind.data[i];
        side[i] = -1;
        if (a->weld.data[i] != i || bi->kind != 0) continue;
        bool foot = b->vf_start[bi->a + 1] > b->vf_start[bi->a];
        for (uint32_t k = b->vf_start[bi->a]; foot && k < b->vf_start[bi->a + 1]; ++k) {
            int part = b->ftag[b->vf_list[k]].part;
            foot = part == G_FOOT_L || part == G_FOOT_R;
        }
        if (foot) side[i] = p[i].x >= 0 ? 0 : 1;
    }
    float *along = kly_alloc(sizeof(float) * n), *wgt = kly_calloc(n, sizeof(float));
    KlyVec3 *sum = kly_alloc(sizeof(KlyVec3) * n);
    uint32_t *cnt = kly_alloc(sizeof(uint32_t) * n);
    for (int sd = 0; sd < 2; ++sd) {
        KlyVec3 heel = bd->land[sd ? L_HEEL_R : L_HEEL_L], tip = bd->land[sd ? L_TOETIP_R : L_TOETIP_L];
        KlyVec3 ball = bd->joint[sd ? J_TOE_R : J_TOE_L];
        KlyVec3 ax = kly_v3_norm(kly_v3(tip.x - heel.x, 0, tip.z - heel.z)), lat = kly_v3_cross(kly_v3(0, 1, 0), ax);
        float s_ball = kly_v3_dot(kly_v3_sub(ball, heel), ax), s0 = s_ball - 0.05f, s1 = -1e9f, sole = 1e9f;
        for (uint32_t i = 0; i < n; ++i) {
            if (side[i] != sd) continue;
            along[i] = kly_v3_dot(kly_v3_sub(p[i], heel), ax);
            sole = fminf(sole, p[i].y), s1 = fmaxf(s1, along[i]);
        }
        float step = (s1 + 1e-4f - s0) / (float)SHOE_BINS;
        if (!(step > 0)) continue;
        /* each section's extent: lateral from x0 to x1, the top (the sole
         * is the foot's) */
        float ext[3][SHOE_BINS];
        bool ok[SHOE_BINS];
        for (int k = 0; k < SHOE_BINS; ++k) ext[0][k] = 1e9f, ext[1][k] = -1e9f, ext[2][k] = -1e9f, ok[k] = false;
        for (uint32_t i = 0; i < n; ++i) {
            if (side[i] != sd || along[i] < s0) continue;
            int k = KLY_MIN((int)((along[i] - s0) / step), SHOE_BINS - 1);
            float x = kly_v3_dot(kly_v3_sub(p[i], heel), lat);
            ext[0][k] = fminf(ext[0][k], x), ext[1][k] = fmaxf(ext[1][k], x), ext[2][k] = fmaxf(ext[2][k], p[i].y), ok[k] = true;
        }
        /* (an empty section takes the one behind it) */
        for (int k = 1; k < SHOE_BINS; ++k)
            if (!ok[k] && ok[k - 1]) ext[0][k] = ext[0][k - 1], ext[1][k] = ext[1][k - 1], ext[2][k] = ext[2][k - 1], ok[k] = true;
        if (!ok[0]) continue;
        /* the widest and highest within 6 mm each way (a toe's dip filled) */
        {
            float t[3][SHOE_BINS];
            int r = KLY_MAX(1, (int)(0.006f / step));
            for (int k = 0; k < SHOE_BINS; ++k) {
                t[0][k] = ext[0][k], t[1][k] = ext[1][k], t[2][k] = ext[2][k];
                for (int m = KLY_MAX(0, k - r); m <= KLY_MIN(SHOE_BINS - 1, k + r); ++m)
                    t[0][k] = fminf(t[0][k], ext[0][m]), t[1][k] = fmaxf(t[1][k], ext[1][m]), t[2][k] = fmaxf(t[2][k], ext[2][m]);
            }
            memcpy(ext, t, sizeof t);
        }
        /* smoothed along the foot over about a centimetre and a half (the
         * toes' steps, and the drop from the instep to them, into one line) */
        int smooth = (int)(2.0f * (0.015f / step) * (0.015f / step));
        for (int it = 0; it < KLY_MIN(smooth, 400); ++it)
            for (int c = 0; c < 3; ++c) {
                float t[SHOE_BINS];
                for (int k = 0; k < SHOE_BINS; ++k) {
                    int km = k ? k - 1 : 0, kp = k + 1 < SHOE_BINS ? k + 1 : k;
                    t[k] = 0.25f * ext[c][km] + 0.5f * ext[c][k] + 0.25f * ext[c][kp];
                }
                memcpy(ext[c], t, sizeof t);
            }
        /* the cap's end rounded over its last 2.5 cm (seen from above and
         * from the side) */
        float sc = s1 - 0.025f;
        ShoeBox box = { heel, ax, lat, s0, step, sole, sc, s1 + 0.004f, ext };
        /* each vertex onto the box at its place along the foot and its
         * angle round the section, then relaxed over it (each to its
         * neighbours' mean put back on the box), so the skin between the
         * toes spreads over the cap instead of folding on it */
        for (uint32_t i = 0; i < n; ++i) {
            wgt[i] = side[i] == sd ? cm_smoothstep(s0, s_ball, along[i]) : 0.0f;
            if (wgt[i] > 0) p[i] = kly_v3_lerp(p0[i], shoe_box_at(&box, p0[i]), wgt[i]);
        }
        for (int it = 0; it < 40; ++it) {
            for (uint32_t i = 0; i < n; ++i) sum[i] = kly_v3(0, 0, 0), cnt[i] = 0;
            for (uint32_t t = 0; t + 2 < a->tri.len; t += 3)
                for (int e = 0; e < 3; ++e) {
                    uint32_t u = a->weld.data[a->tri.data[t + e]], v = a->weld.data[a->tri.data[t + (e + 1) % 3]];
                    if (wgt[u] > 0) sum[u] = kly_v3_add(sum[u], p[v]), cnt[u]++;
                    if (wgt[v] > 0) sum[v] = kly_v3_add(sum[v], p[u]), cnt[v]++;
                }
            for (uint32_t i = 0; i < n; ++i)
                if (wgt[i] > 0 && cnt[i]) {
                    /* (at its own place along the foot: only its angle
                     * relaxes, so the cap's end keeps its vertices) */
                    KlyVec3 m = kly_v3_scale(sum[i], 1.0f / (float)cnt[i]);
                    m = kly_v3_add(m, kly_v3_scale(ax, along[i] - kly_v3_dot(kly_v3_sub(m, heel), ax)));
                    sum[i] = kly_v3_lerp(p0[i], shoe_box_at(&box, m), wgt[i]);
                }
            for (uint32_t i = 0; i < n; ++i)
                if (wgt[i] > 0 && cnt[i]) p[i] = sum[i];
        }
        /* the sole: flat */
        for (uint32_t i = 0; i < n; ++i)
            if (side[i] == sd && p[i].y < sole + 0.004f) p[i].y = sole;
    }
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t wi = a->weld.data[i];
        if (side[wi] < 0) continue;
        p[i] = p[wi];
        if (kly_v3_dist(p[wi], p0[wi]) > 1e-4f) a->bind.data[i].kind = 1;
    }
    kly_free(p0);
    kly_free(side);
    kly_free(along);
    kly_free(wgt);
    kly_free(sum);
    kly_free(cnt);
}

bool attach_garment(const CharBase *b, KlyCharGarmentKind kind, uint32_t rank, CharAttach *out) {
    memset(out, 0, sizeof *out);
    out->material = (uint8_t)(MAT_GARMENT + kind);
    float off = 0.0035f + 0.0035f * (float)rank + (kind == KLY_CHAR_GARMENT_COAT ? 0.008f : 0.0f) +
                (kind == KLY_CHAR_GARMENT_SHOES ? 0.003f : 0.0f);
    out->min_gap = off * 0.6f;
    GarmentCtx ctx = { &b->rest0, kind, off };
    shell(b, out, garment_field, garment_off, &ctx);
    if (kind == KLY_CHAR_GARMENT_SHOES) shoe_fill(b, out);
    const CharRest *bd = &b->rest0;
    if (kind == KLY_CHAR_GARMENT_SKIRT)
        flare(b->field0, out, 0, bd->joint[J_HIPS].y - 0.03f, bd->joint[J_LEG_L].y + 0.07f, off, 0.07f);
    if (kind == KLY_CHAR_GARMENT_COAT)
        flare(b->field0, out, 1, bd->joint[J_HIPS].y - 0.04f, bd->joint[J_UPLEG_L].y - 0.24f, off, 0.04f);
    attach_bind(b, out, GB(G_TORSO) | GB(G_LEG_L) | GB(G_LEG_R) | GB(G_ARM_L) | GB(G_ARM_R) | GB(G_FOOT_L) | GB(G_FOOT_R));
    return out->p.len > 0;
}

/* ---- the push-out on a displaced body (live morph correctives) ---- */

struct CreaseGrid {
    TriGrid g;
    int32_t *face_q; /* face -> quad of the grid (-1: not in it) */
    uint32_t nq;
    float extent;    /* the largest quad's extent */
};

CreaseGrid *crease_grid_create(const CharBase *b, const KlyVec3 *p, const uint8_t *removed) {
    CreaseGrid *c = KLY_NEW(CreaseGrid);
    grid_build(&c->g, b, p, 0xffffffffu, removed, PUSH_GRID_CELL);
    /* grid_build's quads are the kept faces in face order */
    c->face_q = kly_alloc(sizeof(int32_t) * (b->nf ? b->nf : 1));
    for (uint32_t f = 0; f < b->nf; ++f) {
        bool kept = !(removed && removed[f]) && !(b->ftag[f].flags & FL_ANALYTIC);
        c->face_q[f] = kept ? (int32_t)c->nq++ : -1;
    }
    KLY_CHECK(c->nq == c->g.tri.len / 6);
    for (uint32_t i = 0; i < c->g.sphere.len; ++i) c->extent = fmaxf(c->extent, 2.0f * c->g.sphere.data[i].w);
    return c;
}

void crease_grid_free(CreaseGrid *c) {
    if (!c) return;
    grid_free(&c->g);
    kly_free(c->face_q);
    kly_free(c);
}

float crease_grid_extent(const CreaseGrid *cg) { return cg->extent; }
uint32_t crease_grid_quads(const CreaseGrid *cg) { return cg->nq; }

/* Displaced welded position and normal. */
static KlyVec3 disp_p(const CharPose *ps, const MorphDisp *md, uint32_t v) {
    return md->in_s && md->in_s[v] ? kly_v3_add(ps->p[v], md->dw[v]) : ps->p[v];
}
static KlyVec3 disp_n(const CharPose *ps, const MorphDisp *md, uint32_t v) {
    return md->in_r && md->in_r[v] ? kly_v3_norm(kly_v3_add(ps->n[v], md->dn[v])) : ps->n[v];
}

/* What one target does to the grid's quads: those it moves (a corner in
 * its support) in a sparse grid of their own at their displaced places,
 * and the cells near anything it moves or reshades (a corner with a
 * normal delta), at rest or displaced. Cells are the crease grid's. */
struct CreaseDisp {
    const CreaseGrid *cg;
    uint8_t *qflag;           /* per quad: 1 reshaded, 2 moved */
    uint32_t *qstamp, query;  /* per quad: last search that tested it */
    uint32_t *cell_slot;      /* per cell: its range in cell_q, or UINT32_MAX */
    uint8_t *near;            /* per cell: touched by an affected quad */
    uint32_t nq, ncells;
    KlyVec(uint32_t) quads;   /* affected quads */
    KlyVec(uint32_t) moved;   /* moved quads, local index -> quad */
    KlyVec(KlyVec4) sphere;   /* per moved quad, displaced */
    KlyVec(uint32_t) cells;   /* cells with a slot or near mark */
    KlyVec(uint32_t) range;   /* per slot: the end of its entries in cell_q */
    KlyVec(uint32_t) cell_q;  /* local moved quad indices */
    KlyVec(uint32_t) pairs;   /* (slot, local) while building */
};

CreaseDisp *crease_disp_create(void) { return KLY_NEW(CreaseDisp); }

void crease_disp_free(CreaseDisp *cd) {
    if (!cd) return;
    kly_free(cd->qflag);
    kly_free(cd->qstamp);
    kly_free(cd->cell_slot);
    kly_free(cd->near);
    kly_vec_free(&cd->quads);
    kly_vec_free(&cd->moved);
    kly_vec_free(&cd->sphere);
    kly_vec_free(&cd->cells);
    kly_vec_free(&cd->range);
    kly_vec_free(&cd->cell_q);
    kly_vec_free(&cd->pairs);
    kly_free(cd);
}

/* The query stamps for cg's quads. */
static void disp_stamps(CreaseDisp *cd, const CreaseGrid *cg) {
    if (cd->nq >= cg->nq && cd->qflag) return;
    kly_free(cd->qflag);
    kly_free(cd->qstamp);
    cd->nq = cg->nq + cg->nq / 4 + 1;
    cd->qflag = kly_calloc(cd->nq, 1);
    cd->qstamp = kly_calloc(cd->nq, sizeof(uint32_t));
    cd->query = 0;
}

static void disp_cells(const TriGrid *g, KlyVec3 lo, KlyVec3 hi, int *c0, int *c1) {
    grid_cell_of(g, lo, &c0[0], &c0[1], &c0[2]);
    grid_cell_of(g, hi, &c1[0], &c1[1], &c1[2]);
    c0[0] = KLY_MAX(c0[0], 0), c0[1] = KLY_MAX(c0[1], 0), c0[2] = KLY_MAX(c0[2], 0);
    c1[0] = KLY_MIN(c1[0], g->nx - 1), c1[1] = KLY_MIN(c1[1], g->ny - 1), c1[2] = KLY_MIN(c1[2], g->nz - 1);
}

void crease_disp_begin(CreaseDisp *cd, const CreaseGrid *cg, const CharPose *ps, const MorphDisp *md, const uint32_t *ring,
                       uint32_t nring) {
    const CharBase *b = ps->base;
    const TriGrid *g = &cg->g;
    uint32_t ncells = (uint32_t)(g->nx * g->ny * g->nz);
    disp_stamps(cd, cg);
    if (cd->ncells < ncells || !cd->cell_slot) {
        kly_free(cd->cell_slot);
        kly_free(cd->near);
        cd->ncells = ncells + ncells / 4 + 1;
        cd->cell_slot = kly_alloc(sizeof(uint32_t) * cd->ncells);
        memset(cd->cell_slot, 0xff, sizeof(uint32_t) * cd->ncells);
        cd->near = kly_calloc(cd->ncells, 1);
    }
    cd->cg = cg;
    kly_vec_clear(&cd->quads);
    kly_vec_clear(&cd->moved);
    kly_vec_clear(&cd->sphere);
    kly_vec_clear(&cd->cells);
    kly_vec_clear(&cd->range);
    kly_vec_clear(&cd->cell_q);
    kly_vec_clear(&cd->pairs);
    /* the quads around the reshaded vertices (which include the moved ones) */
    for (uint32_t i = 0; i < nring; ++i) {
        uint32_t v = ring[i];
        for (uint32_t k = b->vf_start[v]; k < b->vf_start[v + 1]; ++k) {
            int32_t q = cg->face_q[b->vf_list[k]];
            if (q < 0 || cd->qflag[q]) continue;
            cd->qflag[q] = 1;
            kly_vec_push(&cd->quads, (uint32_t)q);
        }
    }
    for (uint32_t i = 0; i < cd->quads.len; ++i) {
        uint32_t q = cd->quads.data[i];
        const uint32_t *ti = &g->tri.data[6 * q]; /* a b c, a c d */
        uint32_t cv[4] = { ti[0], ti[1], ti[2], ti[5] };
        bool moved = false;
        KlyVec3 lo = ps->p[cv[0]], hi = lo, dlo, dhi;
        for (int k = 0; k < 4; ++k) {
            moved = moved || (md->in_s && md->in_s[cv[k]]);
            lo = kly_v3_min(lo, ps->p[cv[k]]), hi = kly_v3_max(hi, ps->p[cv[k]]);
        }
        dlo = dhi = disp_p(ps, md, cv[0]);
        for (int k = 1; k < 4; ++k) {
            KlyVec3 x = disp_p(ps, md, cv[k]);
            dlo = kly_v3_min(dlo, x), dhi = kly_v3_max(dhi, x);
        }
        int c0[3], c1[3];
        disp_cells(g, kly_v3_min(lo, dlo), kly_v3_max(hi, dhi), c0, c1);
        for (int z = c0[2]; z <= c1[2]; ++z)
            for (int y = c0[1]; y <= c1[1]; ++y)
                for (int x = c0[0]; x <= c1[0]; ++x) {
                    uint32_t ci = (uint32_t)cell_index(g, x, y, z);
                    if (cd->near[ci]) continue;
                    if (cd->cell_slot[ci] == UINT32_MAX) kly_vec_push(&cd->cells, ci);
                    cd->near[ci] = 1;
                }
        if (!moved) continue;
        cd->qflag[q] = 2;
        uint32_t local = cd->moved.len;
        kly_vec_push(&cd->moved, q);
        KlyVec3 m = kly_v3_scale(kly_v3_add(dlo, dhi), 0.5f);
        float r2 = 0;
        for (int k = 0; k < 4; ++k) r2 = fmaxf(r2, kly_v3_len2(kly_v3_sub(m, disp_p(ps, md, cv[k]))));
        kly_vec_push(&cd->sphere, kly_v4(m.x, m.y, m.z, sqrtf(r2) * 1.0001f + 1e-6f));
        disp_cells(g, dlo, dhi, c0, c1);
        for (int z = c0[2]; z <= c1[2]; ++z)
            for (int y = c0[1]; y <= c1[1]; ++y)
                for (int x = c0[0]; x <= c1[0]; ++x) {
                    uint32_t ci = (uint32_t)cell_index(g, x, y, z);
                    if (cd->cell_slot[ci] == UINT32_MAX) {
                        if (!cd->near[ci]) kly_vec_push(&cd->cells, ci);
                        cd->cell_slot[ci] = cd->range.len;
                        kly_vec_push(&cd->range, 0);
                    }
                    kly_vec_push(&cd->pairs, cd->cell_slot[ci]);
                    kly_vec_push(&cd->pairs, local);
                }
    }
    /* the moved quads by cell (counting sort over the slots): range[s]
     * ends slot s's entries, which start at range[s - 1] (0 for the first) */
    uint32_t ns = cd->range.len;
    kly_vec_push(&cd->range, 0);
    for (uint32_t i = 0; i < cd->pairs.len; i += 2) cd->range.data[cd->pairs.data[i] + 1]++;
    for (uint32_t s = 0; s < ns; ++s) cd->range.data[s + 1] += cd->range.data[s];
    kly_vec_resize(&cd->cell_q, cd->pairs.len / 2);
    for (uint32_t i = 0; i < cd->pairs.len; i += 2) cd->cell_q.data[cd->range.data[cd->pairs.data[i]]++] = cd->pairs.data[i + 1];
}

void crease_disp_end(CreaseDisp *cd) {
    for (uint32_t i = 0; i < cd->quads.len; ++i) cd->qflag[cd->quads.data[i]] = 0;
    for (uint32_t i = 0; i < cd->cells.len; ++i) {
        cd->cell_slot[cd->cells.data[i]] = UINT32_MAX;
        cd->near[cd->cells.data[i]] = 0;
    }
    kly_vec_clear(&cd->quads);
    kly_vec_clear(&cd->cells);
}

bool crease_disp_near(const CreaseDisp *cd, KlyVec3 p, float reach) {
    /* the cells the cube of half side reach around p overlaps: a moved or
     * reshaded quad within reach of p has a point in the cube, so its
     * box's cells (near) include one of them */
    const TriGrid *g = &cd->cg->g;
    int x0, y0, z0, x1, y1, z1;
    grid_cell_of(g, kly_v3_sub(p, kly_v3(reach, reach, reach)), &x0, &y0, &z0);
    grid_cell_of(g, kly_v3_add(p, kly_v3(reach, reach, reach)), &x1, &y1, &z1);
    if (x0 < 0 || y0 < 0 || z0 < 0 || x1 >= g->nx || y1 >= g->ny || z1 >= g->nz) return true;
    for (int z = z0; z <= z1; ++z)
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                if (cd->near[cell_index(g, x, y, z)]) return true;
    return false;
}

/* The nearest triangle to p closer than sqrt(h->best) (ties: the lower
 * triangle): the minimum the cube search of the push finds, by rings of
 * cells around p until nothing outside can be nearer, over the quads at
 * rest (with cd: those the morph doesn't move), then (with cd) the moved
 * quads at their displaced places. The order only changes which quads
 * are tested, never the minimum. */
typedef struct CreaseHit {
    float best, u, v;
    uint32_t t;
    KlyVec3 q;
    bool found;
} CreaseHit;

static void crease_test(const TriGrid *g, const CharPose *ps, const MorphDisp *md, uint32_t qi, KlyVec3 p, CreaseHit *h) {
    for (uint32_t t = 2 * qi; t < 2 * qi + 2; ++t) {
        const uint32_t *ti = &g->tri.data[3 * t];
        float uu, vv;
        KlyVec3 c = closest_on_tri(p, disp_p(ps, md, ti[0]), disp_p(ps, md, ti[1]), disp_p(ps, md, ti[2]), &uu, &vv);
        float d = kly_v3_len2(kly_v3_sub(p, c));
        if (d < h->best || (d == h->best && h->found && t < h->t)) h->best = d, h->t = t, h->q = c, h->u = uu, h->v = vv, h->found = true;
    }
}

static void crease_nearest(const CreaseGrid *cg, const CreaseDisp *cd, uint32_t *stamp, uint32_t *query, const CharPose *ps,
                           const MorphDisp *md, KlyVec3 p, float limit, CreaseHit *h) {
    const TriGrid *g = &cg->g;
    int r = (int)ceilf(limit / g->cell), cx, cy, cz;
    grid_cell_of(g, p, &cx, &cy, &cz);
    float fx = p.x - (g->lo.x + (float)cx * g->cell), fy = p.y - (g->lo.y + (float)cy * g->cell);
    float fz = p.z - (g->lo.z + (float)cz * g->cell);
    float m0 = fminf(fminf(fminf(fx, g->cell - fx), fminf(fy, g->cell - fy)), fminf(fz, g->cell - fz)) - 1e-5f;
    m0 = m0 > 0 ? m0 : 0;
    for (int pass = 0; pass < (cd ? 2 : 1); ++pass) {
        if (++*query == 0) {
            memset(stamp, 0, sizeof(uint32_t) * cg->nq);
            *query = 1;
        }
        uint32_t qid = *query;
        for (int ring = 0; ring <= r; ++ring) {
            for (int z = cz - ring; z <= cz + ring; ++z)
                for (int y = cy - ring; y <= cy + ring; ++y)
                    for (int x = cx - ring; x <= cx + ring; ++x) {
                        if (ring && abs(x - cx) != ring && abs(y - cy) != ring && abs(z - cz) != ring) continue;
                        int ci = cell_index(g, x, y, z);
                        if (ci < 0) continue;
                        if (!pass) {
                            for (uint32_t e = g->cell_start[ci]; e < g->cell_start[ci + 1]; ++e) {
                                uint32_t qi = g->cell_tri[e];
                                if (stamp[qi] == qid || (cd && cd->qflag[qi] == 2)) continue;
                                stamp[qi] = qid;
                                const KlyVec4 *sp = &g->sphere.data[qi];
                                float dx = p.x - sp->x, dy = p.y - sp->y, dz = p.z - sp->z, rr = sqrtf(h->best) + sp->w;
                                if (dx * dx + dy * dy + dz * dz > rr * rr) continue;
                                crease_test(g, ps, md, qi, p, h);
                            }
                        } else {
                            uint32_t s = cd->cell_slot[ci];
                            if (s == UINT32_MAX) continue;
                            for (uint32_t e = s ? cd->range.data[s - 1] : 0; e < cd->range.data[s]; ++e) {
                                uint32_t local = cd->cell_q.data[e], qi = cd->moved.data[local];
                                if (stamp[qi] == qid) continue;
                                stamp[qi] = qid;
                                const KlyVec4 *sp = &cd->sphere.data[local];
                                float dx = p.x - sp->x, dy = p.y - sp->y, dz = p.z - sp->z, rr = sqrtf(h->best) + sp->w;
                                if (dx * dx + dy * dy + dz * dz > rr * rr) continue;
                                crease_test(g, ps, md, qi, p, h);
                            }
                        }
                    }
            /* anything outside the searched cube is at least this far */
            float outside = (float)ring * g->cell + m0;
            if (outside * outside > h->best) break;
        }
    }
}

/* ring_clear on the displaced body: p at least gap outside every
 * triangle around welded vertex a (the same decision as on a body whose
 * positions were the displaced ones). */
static bool ring_clear_disp(const CharBase *b, const CharPose *ps, const MorphDisp *md, uint32_t a, KlyVec3 p, float gap) {
    bool planes = true;
    for (uint32_t k = b->vf_start[a]; k < b->vf_start[a + 1] && planes; ++k) {
        const uint32_t *q = &b->quads[4 * b->vf_list[k]];
        for (int t = 0; t < 2 && planes; ++t) {
            KlyVec3 x = disp_p(ps, md, q[0]), y = disp_p(ps, md, q[t + 1]), z = disp_p(ps, md, q[t + 2]);
            KlyVec3 fn = kly_v3_cross(kly_v3_sub(y, x), kly_v3_sub(z, x));
            float sd = kly_v3_dot(kly_v3_sub(p, x), fn), n2 = kly_v3_len2(fn);
            planes = n2 > 0 && sd > 0 && sd * sd >= gap * gap * n2;
        }
    }
    if (planes) return true;
    float best = 1e9f, sd = 1e9f;
    for (uint32_t k = b->vf_start[a]; k < b->vf_start[a + 1]; ++k) {
        const uint32_t *q = &b->quads[4 * b->vf_list[k]];
        for (int t = 0; t < 2; ++t) {
            KlyVec3 x = disp_p(ps, md, q[0]), y = disp_p(ps, md, q[t + 1]), z = disp_p(ps, md, q[t + 2]);
            float u, v;
            KlyVec3 c = closest_on_tri(p, x, y, z, &u, &v);
            float d = kly_v3_dist(p, c);
            if (d < best) {
                KlyVec3 fn = kly_v3_cross(kly_v3_sub(y, x), kly_v3_sub(z, x));
                best = d;
                sd = kly_v3_dot(kly_v3_sub(p, c), fn) < 0 ? -d : d;
            }
        }
    }
    return sd >= gap;
}

/* push_vertex against the body displaced by a morph (cd: what the morph
 * moves; NULL: the rest body): the same steps (a shell vertex clear of
 * its own skin's triangles stays, or stays when nothing else comes within
 * its clearance; up to eight pushes). */
static KlyVec3 crease_run(const CreaseGrid *cg, const CreaseDisp *cd, uint32_t *stamp, uint32_t *query, const CharPose *ps,
                          const MorphDisp *md, const CharBind *bd, float gap0, KlyVec3 p, CreasePath *path) {
    const CharBase *b = ps->base;
    const TriGrid *g = &cg->g;
    float gap = gap0 * (bd && bd->kind == 0 && bd->off.y > 0 ? bd->off.y : 1.0f);
    if (path) path->n = 0, path->early = false;
    if (gap < 1e-5f) return p;
    if (bd && bd->kind == 0 && bd->off.z < 1.5f && bd->off.x * ps->scale >= gap && ring_clear_disp(b, ps, md, bd->a, p, gap)) {
        if (bd->off.z == 0.0f) {
            if (path) path->p[0] = p, path->reach[0] = 0.0f, path->n = 1, path->early = true;
            return p;
        }
        CreaseHit h = { gap * gap, 0, 0, 0, p, false };
        crease_nearest(cg, cd, stamp, query, ps, md, p, gap, &h);
        if (!h.found) {
            if (path) path->p[0] = p, path->reach[0] = gap, path->n = 1, path->early = true;
            return p;
        }
    }
    for (int it = 0; it < 8; ++it) {
        CreaseHit h = { (gap + 0.03f) * (gap + 0.03f), 0, 0, 0, p, false };
        crease_nearest(cg, cd, stamp, query, ps, md, p, gap + 0.03f, &h);
        if (path && path->n < 4) {
            path->p[path->n] = p;
            path->reach[path->n] = h.found ? sqrtf(h.best) : gap + 0.03f;
            path->n++;
        } else if (path) {
            /* (a fifth search: the reach of the last point recorded covers it) */
            path->reach[3] = fmaxf(path->reach[3], kly_v3_dist(p, path->p[3]) + (h.found ? sqrtf(h.best) : gap + 0.03f));
        }
        if (!h.found) break;
        const uint32_t *ti = &g->tri.data[3 * h.t];
        if (bd && bd->kind == 0 && !near_vertex(b, bd->a, ti[0]) && !near_vertex(b, bd->a, ti[1]) && !near_vertex(b, bd->a, ti[2]) &&
            sqrtf(h.best) < gap)
            return kly_v3_add(disp_p(ps, md, bd->a), kly_v3_scale(disp_n(ps, md, bd->a), 0.0004f * ps->scale));
        KlyVec3 n = kly_v3_norm(kly_v3_add(kly_v3_add(kly_v3_scale(disp_n(ps, md, ti[0]), 1.0f - h.u - h.v), kly_v3_scale(disp_n(ps, md, ti[1]), h.u)),
                                           kly_v3_scale(disp_n(ps, md, ti[2]), h.v)));
        float dist = sqrtf(h.best);
        if (kly_v3_dot(kly_v3_sub(p, h.q), n) < 0) dist = -dist;
        if (dist >= gap - 1e-6f) break;
        p = kly_v3_add(h.q, kly_v3_scale(n, gap));
    }
    return p;
}

KlyVec3 crease_push(CreaseDisp *scratch, const CreaseGrid *cg, const CharPose *ps, const CharBind *bd, float gap0, KlyVec3 p,
                    CreasePath *path) {
    MorphDisp md0 = { NULL, NULL, NULL, NULL, 0 };
    disp_stamps(scratch, cg);
    return crease_run(cg, NULL, scratch->qstamp, &scratch->query, ps, &md0, bd, gap0, p, path);
}

KlyVec3 crease_push_disp(CreaseDisp *cd, const CharPose *ps, const MorphDisp *md, const CharBind *bd, float gap0, KlyVec3 p) {
    return crease_run(cd->cg, cd, cd->qstamp, &cd->query, ps, md, bd, gap0, p, NULL);
}
