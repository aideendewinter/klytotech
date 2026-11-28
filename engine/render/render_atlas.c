/* HLOD material atlases (kly_hlod_bake_atlas, render.h): new UVs for a
 * simplified HLOD mesh and its source materials baked into one base
 * colour / normal / ORM atlas, so a zone's distant LOD draws with one
 * material.
 *
 *   charts   triangles are grouped by their dominant axis (six directions)
 *            and connectivity, and each group is projected onto the plane
 *            of its axis (a height field over it, so it does not fold)
 *   packing  chart rectangles go on shelves, tallest first, at the largest
 *            texel density (texels per metre) that fits, with padding
 *   baking   every texel inside an atlas triangle takes the source
 *            material at the triangle's interpolated source UV: base
 *            colour (alpha for masked materials), occlusion / roughness /
 *            metallic, and the normal map moved from the source triangle's
 *            tangent frame into the chart's
 *   seams    empty texels take their neighbours' values (dilation) so
 *            filtering and mips don't bleed background in
 *
 * Textures map with the UV set they name (glTF texCoord 0 or 1) and base
 * colour is multiplied by the vertex colour. Shader-graph materials
 * (KlyHlodAtlasMaterial.gpu) bake their fallback factors here and their
 * triangles are recorded for kly_hlod_atlas_bake_gpu, which draws them
 * with their shaders on the main thread (render_renderer.c) and merges the
 * result back here (atlas_gpu_merge). Pure CPU and deterministic: every
 * loop runs in input order. */
#include "render_internal.h"

#include <math.h>
#include <stdlib.h>

#define ATLAS_PAD 2u     /* texels around each chart */
#define ATLAS_DILATE 4u  /* dilation passes over empty texels */

typedef KlyVec(uint32_t) U32Vec;

/* ---- CPU sampling ------------------------------------------------------------------- */

static KlyVec4 sample(const KlyAtlasImage *im, KlyVec2 uv, KlyVec4 dflt) {
    if (!im->width || !im->height || !im->rgba) return dflt;
    float x = uv.x * (float)im->width - 0.5f, y = uv.y * (float)im->height - 0.5f;
    float fx = floorf(x), fy = floorf(y);
    float tx = x - fx, ty = y - fy;
    KlyVec4 acc = kly_v4(0, 0, 0, 0);
    for (int k = 0; k < 4; k++) {
        int ix = (int)fx + (k & 1), iy = (int)fy + (k >> 1);
        /* repeat addressing, like the material sampler */
        ix = ((ix % (int)im->width) + (int)im->width) % (int)im->width;
        iy = ((iy % (int)im->height) + (int)im->height) % (int)im->height;
        const uint8_t *p = &im->rgba[((size_t)iy * im->width + (size_t)ix) * 4];
        float w = ((k & 1) ? tx : 1.0f - tx) * ((k >> 1) ? ty : 1.0f - ty);
        acc.x += w * (float)p[0] / 255.0f;
        acc.y += w * (float)p[1] / 255.0f;
        acc.z += w * (float)p[2] / 255.0f;
        acc.w += w * (float)p[3] / 255.0f;
    }
    return acc;
}

static uint8_t to_u8(float v) { return (uint8_t)lrintf(KLY_CLAMP(v, 0.0f, 1.0f) * 255.0f); }

/* ---- charts --------------------------------------------------------------------------- */

static const KlyVec3 g_axes[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

static uint32_t dominant_axis(KlyVec3 n) {
    uint32_t best = 0;
    float bd = -INFINITY;
    for (uint32_t a = 0; a < 6; a++) {
        float d = kly_v3_dot(n, g_axes[a]);
        if (d > bd) bd = d, best = a;
    }
    return best;
}

/* Chart plane basis: t along u, b = n x t along v. */
static void axis_basis(uint32_t axis, KlyVec3 *t, KlyVec3 *b) {
    KlyVec3 n = g_axes[axis];
    *t = axis < 2 ? kly_v3(0, 0, 1) : kly_v3(1, 0, 0);
    *b = kly_v3_cross(n, *t);
}

typedef struct Chart {
    uint32_t axis;
    uint32_t first_tri, tri_count; /* into the chart-ordered triangle list */
    float umin, vmin, umax, vmax;  /* metres in the chart plane */
    uint32_t w, h;                 /* texels, padding included */
    uint32_t x, y;                 /* placement */
} Chart;

static uint64_t edge_key(uint32_t a, uint32_t b) { return a < b ? ((uint64_t)a << 32) | b : ((uint64_t)b << 32) | a; }

typedef struct ChartOrder {
    uint32_t h, index;
} ChartOrder;

static int taller_first(const void *pa, const void *pb) {
    const ChartOrder *a = pa, *b = pb;
    if (a->h != b->h) return a->h > b->h ? -1 : 1;
    return a->index < b->index ? -1 : a->index > b->index;
}

/* Shelf packing at `density`; false when the charts don't fit. */
static bool pack(Chart *charts, uint32_t n, float density, uint32_t size, ChartOrder *order) {
    for (uint32_t i = 0; i < n; i++) {
        Chart *c = &charts[i];
        c->w = (uint32_t)ceilf((c->umax - c->umin) * density) + 1 + 2 * ATLAS_PAD;
        c->h = (uint32_t)ceilf((c->vmax - c->vmin) * density) + 1 + 2 * ATLAS_PAD;
        if (c->w > size || c->h > size) return false;
        order[i] = (ChartOrder){ c->h, i };
    }
    qsort(order, n, sizeof *order, taller_first);
    uint32_t x = 0, y = 0, shelf = 0;
    for (uint32_t k = 0; k < n; k++) {
        Chart *c = &charts[order[k].index];
        if (x + c->w > size) {
            y += shelf;
            x = 0;
            shelf = 0;
        }
        if (y + c->h > size) return false;
        c->x = x;
        c->y = y;
        x += c->w;
        shelf = KLY_MAX(shelf, c->h);
    }
    return true;
}

/* ---- baking ----------------------------------------------------------------------------- */

typedef struct Texel {
    float base[4], orm[4], normal[4], emissive[4];
    bool set;
} Texel;

/* The source triangle's tangent frame from its positions and UVs. */
static void source_frame(const KlyVec3 p[3], const KlyVec2 uv[3], KlyVec3 n, KlyVec3 *t, KlyVec3 *b) {
    KlyVec3 e1 = kly_v3_sub(p[1], p[0]), e2 = kly_v3_sub(p[2], p[0]);
    float du1 = uv[1].x - uv[0].x, dv1 = uv[1].y - uv[0].y, du2 = uv[2].x - uv[0].x, dv2 = uv[2].y - uv[0].y;
    float det = du1 * dv2 - du2 * dv1;
    if (fabsf(det) < 1e-12f) {
        KlyVec3 up = fabsf(n.y) > 0.99f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        *t = kly_v3_norm(kly_v3_cross(up, n));
        *b = kly_v3_cross(n, *t);
        return;
    }
    float r = 1.0f / det;
    KlyVec3 tt = kly_v3_scale(kly_v3_sub(kly_v3_scale(e1, dv2), kly_v3_scale(e2, dv1)), r);
    KlyVec3 bb = kly_v3_scale(kly_v3_sub(kly_v3_scale(e2, du1), kly_v3_scale(e1, du2)), r);
    *t = kly_v3_norm(kly_v3_sub(tt, kly_v3_scale(n, kly_v3_dot(n, tt))));
    /* keep the source's handedness */
    KlyVec3 bo = kly_v3_cross(n, *t);
    *b = kly_v3_dot(bo, bb) < 0 ? kly_v3_neg(bo) : bo;
}

/* A texture's UV: its set (glTF texCoord). */
static KlyVec2 set_uv(const KlyAtlasImage *im, KlyVec2 uv0, KlyVec2 uv1) { return im->uv_set == 1 ? uv1 : uv0; }

static void bake_texel(Texel *tx, const KlyHlodAtlasMaterial *m, KlyVec2 uv0, KlyVec2 uv1, KlyVec4 vc, KlyVec3 ng, KlyVec3 tc,
                       KlyVec3 st, KlyVec3 sb, KlyVec3 sn) {
    const KlyMaterialDesc *d = &m->desc;
#define UV(im) set_uv(&(im), uv0, uv1)
    KlyVec4 base = sample(&m->base, UV(m->base), kly_v4(1, 1, 1, 1));
    base = kly_v4(base.x * vc.x, base.y * vc.y, base.z * vc.z, base.w * vc.w); /* COLOR_0, like the built-in shader */
    float alpha = (d->flags & (KLY_RENDER_MATERIAL_ALPHA_MASK | KLY_RENDER_MATERIAL_ALPHA_BLEND)) ? base.w * d->base_color.w : 1.0f;
    KlyVec4 em = sample(&m->emissive, UV(m->emissive), kly_v4(1, 1, 1, 1));
    tx->emissive[0] = fmaxf(d->emissive.x * em.x, 0.0f);
    tx->emissive[1] = fmaxf(d->emissive.y * em.y, 0.0f);
    tx->emissive[2] = fmaxf(d->emissive.z * em.z, 0.0f);
    tx->emissive[3] = 1.0f;
    tx->base[0] = base.x * d->base_color.x;
    tx->base[1] = base.y * d->base_color.y;
    tx->base[2] = base.z * d->base_color.z;
    tx->base[3] = alpha;
    KlyVec4 mr = sample(&m->metal_rough, UV(m->metal_rough), kly_v4(1, 1, 1, 1));
    float occ = 1.0f;
    if (m->occlusion.width) {
        float s = d->occlusion_strength > 0 ? d->occlusion_strength : 1.0f;
        occ = 1.0f + (sample(&m->occlusion, UV(m->occlusion), kly_v4(1, 1, 1, 1)).x - 1.0f) * s;
    }
    tx->orm[0] = occ;
    tx->orm[1] = KLY_CLAMP(d->roughness * mr.y, 0.0f, 1.0f);
    tx->orm[2] = KLY_CLAMP(d->metallic * mr.z, 0.0f, 1.0f);
    tx->orm[3] = 1.0f;
    /* the surface normal in world space, then in the chart's tangent frame */
    KlyVec3 w = sn;
    if (m->normal.width) {
        KlyVec4 nm = sample(&m->normal, UV(m->normal), kly_v4(0.5f, 0.5f, 1, 1));
        float sc = d->normal_scale != 0 ? d->normal_scale : 1.0f;
        float x = (nm.x * 2.0f - 1.0f) * sc, y = (nm.y * 2.0f - 1.0f) * sc;
        float z = sqrtf(KLY_MAX(1.0f - x * x - y * y, 0.0f));
        w = kly_v3_norm(kly_v3_add(kly_v3_add(kly_v3_scale(st, x), kly_v3_scale(sb, y)), kly_v3_scale(sn, z)));
    }
    KlyVec3 t = kly_v3_sub(tc, kly_v3_scale(ng, kly_v3_dot(ng, tc)));
    float tl = kly_v3_len(t);
    t = tl > 1e-6f ? kly_v3_scale(t, 1.0f / tl) : kly_v3(1, 0, 0);
    KlyVec3 b = kly_v3_cross(ng, t);
    tx->normal[0] = kly_v3_dot(w, t) * 0.5f + 0.5f;
    tx->normal[1] = kly_v3_dot(w, b) * 0.5f + 0.5f;
    tx->normal[2] = KLY_MAX(kly_v3_dot(w, ng), 0.0f);
    tx->normal[3] = 1.0f;
    tx->set = true;
#undef UV
}

/* Empty texels take the average of their set neighbours, a few rings deep. */
static void dilate(Texel *t, uint32_t size) {
    bool *next = KLY_NEW_ARRAY(bool, (size_t)size * size);
    for (uint32_t pass = 0; pass < ATLAS_DILATE; pass++) {
        for (uint32_t i = 0; i < size * size; i++) next[i] = t[i].set;
        for (uint32_t y = 0; y < size; y++) {
            for (uint32_t x = 0; x < size; x++) {
                Texel *c = &t[(size_t)y * size + x];
                if (c->set) continue;
                float acc[16] = { 0 };
                uint32_t n = 0;
                for (int dy = -1; dy <= 1; dy++)
                    for (int dx = -1; dx <= 1; dx++) {
                        int nx = (int)x + dx, ny = (int)y + dy;
                        if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= (int)size || ny >= (int)size) continue;
                        const Texel *o = &t[(size_t)ny * size + (size_t)nx];
                        if (!o->set) continue;
                        for (int k = 0; k < 4; k++)
                            acc[k] += o->base[k], acc[4 + k] += o->orm[k], acc[8 + k] += o->normal[k], acc[12 + k] += o->emissive[k];
                        n++;
                    }
                if (!n) continue;
                for (int k = 0; k < 4; k++)
                    c->base[k] = acc[k] / n, c->orm[k] = acc[4 + k] / n, c->normal[k] = acc[8 + k] / n, c->emissive[k] = acc[12 + k] / n;
                next[(size_t)y * size + x] = true;
            }
        }
        for (uint32_t i = 0; i < size * size; i++) t[i].set = next[i];
    }
    kly_free(next);
}

/* Mip chain by 2x2 box filter, mips concatenated after mip 0. */
static uint8_t *build_mips(const uint8_t *top, uint32_t size, uint32_t mips, uint64_t *offsets) {
    uint64_t total = 0;
    for (uint32_t m = 0; m < mips; m++) {
        offsets[m] = total;
        uint32_t s = KLY_MAX(size >> m, 1u);
        total += (uint64_t)s * s * 4;
    }
    uint8_t *out = kly_alloc((size_t)total);
    memcpy(out, top, (size_t)size * size * 4);
    for (uint32_t m = 1; m < mips; m++) {
        uint32_t ps = KLY_MAX(size >> (m - 1), 1u), s = KLY_MAX(size >> m, 1u);
        const uint8_t *src = out + offsets[m - 1];
        uint8_t *dst = out + offsets[m];
        for (uint32_t y = 0; y < s; y++)
            for (uint32_t x = 0; x < s; x++)
                for (int k = 0; k < 4; k++) {
                    uint32_t x0 = KLY_MIN(x * 2, ps - 1), x1 = KLY_MIN(x * 2 + 1, ps - 1);
                    uint32_t y0 = KLY_MIN(y * 2, ps - 1), y1 = KLY_MIN(y * 2 + 1, ps - 1);
                    uint32_t sum = src[(y0 * ps + x0) * 4 + k] + src[(y0 * ps + x1) * 4 + k] + src[(y1 * ps + x0) * 4 + k] +
                                   src[(y1 * ps + x1) * 4 + k];
                    dst[(y * s + x) * 4 + k] = (uint8_t)((sum + 2) / 4);
                }
    }
    return out;
}

bool kly_hlod_bake_atlas(KlyHlodMesh *mesh, const KlyHlodAtlasMaterial *mats, uint32_t mat_count, uint32_t size, KlyHlodAtlas *out) {
    memset(out, 0, sizeof *out);
    size = size ? KLY_CLAMP(size, 16u, 4096u) : 512u;
    uint32_t tris = mesh->index_count / 3;
    /* triangles that go into the atlas (not alpha-blended), with their material */
    uint32_t *tri_mat = KLY_NEW_ARRAY(uint32_t, tris ? tris : 1);
    bool *baked = KLY_NEW_ARRAY(bool, tris ? tris : 1);
    bool *blend_tri = KLY_NEW_ARRAY(bool, tris ? tris : 1);
    uint32_t nbake = 0;
    for (uint32_t s = 0; s < mesh->submesh_count; s++) {
        const KlySubmesh *sm = &mesh->submeshes[s];
        bool blend = sm->material < mat_count && (mats[sm->material].desc.flags & KLY_RENDER_MATERIAL_ALPHA_BLEND);
        for (uint32_t t = sm->first_index / 3; t < (sm->first_index + sm->index_count) / 3 && t < tris; t++) {
            tri_mat[t] = sm->material;
            baked[t] = sm->material < mat_count;
            blend_tri[t] = blend;
            nbake += baked[t];
        }
    }
    if (!nbake) {
        kly_free(tri_mat);
        kly_free(baked);
        kly_free(blend_tri);
        return false;
    }
    const KlyVec3 *P = mesh->positions;
    /* face normals, axes, adjacency by shared edges */
    uint32_t *axis = KLY_NEW_ARRAY(uint32_t, tris);
    for (uint32_t t = 0; t < tris; t++) {
        const uint32_t *ix = &mesh->indices[t * 3];
        KlyVec3 n = kly_v3_cross(kly_v3_sub(P[ix[1]], P[ix[0]]), kly_v3_sub(P[ix[2]], P[ix[0]]));
        axis[t] = dominant_axis(kly_v3_len2(n) > 0 ? kly_v3_norm(n) : kly_v3(0, 1, 0));
    }
    KlyMap edges = { 0 };
    uint32_t *nbr = KLY_NEW_ARRAY(uint32_t, (size_t)tris * 3);
    for (uint32_t i = 0; i < tris * 3; i++) nbr[i] = UINT32_MAX;
    for (uint32_t t = 0; t < tris; t++) {
        if (!baked[t]) continue;
        for (int e = 0; e < 3; e++) {
            uint64_t k = edge_key(mesh->indices[t * 3 + e], mesh->indices[t * 3 + (e + 1) % 3]);
            uint64_t other = kly_map_get_or(&edges, k, 0);
            if (!other) {
                kly_map_set(&edges, k, ((uint64_t)t << 2 | (uint64_t)e) + 1);
            } else {
                uint32_t ot = (uint32_t)((other - 1) >> 2), oe = (uint32_t)((other - 1) & 3);
                if (nbr[ot * 3 + oe] == UINT32_MAX && nbr[t * 3 + e] == UINT32_MAX) {
                    nbr[ot * 3 + oe] = t;
                    nbr[t * 3 + e] = ot;
                }
            }
        }
    }
    kly_map_free(&edges);
    /* charts: flood fill over neighbours of the same axis, in triangle order */
    uint32_t *chart_of = KLY_NEW_ARRAY(uint32_t, tris);
    for (uint32_t t = 0; t < tris; t++) chart_of[t] = UINT32_MAX;
    KlyVec(Chart) charts = { 0 };
    U32Vec order = { 0 }, stack = { 0 };
    for (uint32_t seed = 0; seed < tris; seed++) {
        if (!baked[seed] || chart_of[seed] != UINT32_MAX) continue;
        Chart c = { .axis = axis[seed], .first_tri = order.len, .umin = INFINITY, .vmin = INFINITY, .umax = -INFINITY,
                    .vmax = -INFINITY };
        uint32_t ci = charts.len;
        kly_vec_push(&stack, seed);
        chart_of[seed] = ci;
        KlyVec3 tb, bb;
        axis_basis(c.axis, &tb, &bb);
        while (stack.len) {
            uint32_t t = stack.data[--stack.len];
            kly_vec_push(&order, t);
            for (int k = 0; k < 3; k++) {
                KlyVec3 p = P[mesh->indices[t * 3 + k]];
                float u = kly_v3_dot(p, tb), v = kly_v3_dot(p, bb);
                c.umin = fminf(c.umin, u), c.umax = fmaxf(c.umax, u), c.vmin = fminf(c.vmin, v), c.vmax = fmaxf(c.vmax, v);
            }
            for (int e = 0; e < 3; e++) {
                uint32_t o = nbr[t * 3 + e];
                if (o == UINT32_MAX || chart_of[o] != UINT32_MAX || axis[o] != c.axis || blend_tri[o] != blend_tri[seed]) continue;
                chart_of[o] = ci;
                kly_vec_push(&stack, o);
            }
        }
        c.tri_count = order.len - c.first_tri;
        kly_vec_push(&charts, c);
    }
    kly_vec_free(&stack);
    /* the largest density that packs */
    double area = 0;
    kly_vec_foreach(Chart, c, &charts) area += (double)(c->umax - c->umin + 1e-3f) * (double)(c->vmax - c->vmin + 1e-3f);
    float density = (float)sqrt(0.55 * (double)size * size / KLY_MAX(area, 1e-6));
    ChartOrder *ord = KLY_NEW_ARRAY(ChartOrder, charts.len);
    bool packed = false;
    for (int attempt = 0; attempt < 40 && !packed; attempt++) {
        packed = pack(charts.data, charts.len, density, size, ord);
        if (!packed) density *= 0.85f;
    }
    kly_free(ord);
    if (!packed) { /* too many charts for the atlas: keep the source materials */
        kly_free(tri_mat);
        kly_free(baked);
        kly_free(blend_tri);
        kly_free(axis);
        kly_free(nbr);
        kly_free(chart_of);
        kly_vec_free(&charts);
        kly_vec_free(&order);
        return false;
    }
    /* new vertices: one per (chart, source vertex) for baked triangles, the
     * source vertex itself for kept ones */
    KlyVec(KlyVec3) np = { 0 }, nn = { 0 };
    KlyVec(KlyVec2) nuv = { 0 };
    KlyVec(KlyVec4) ntan = { 0 };
    U32Vec nidx = { 0 }, bidx = { 0 }; /* opaque / alpha-blended triangles */
    KlyMap vmap = { 0 };
    float inv = 1.0f / (float)size;
    Texel *tex = KLY_NEW_ARRAY(Texel, (size_t)size * size);
    /* the GPU bake's record: triangles of gpu materials, per material */
    bool any_gpu = false;
    for (uint32_t m = 0; m < mat_count; m++) any_gpu |= mats[m].gpu;
    KlyVec(KlyAtlasBakeVertex) gpu_verts = { 0 };
    U32Vec *gpu_tris = KLY_NEW_ARRAY(U32Vec, mat_count ? mat_count : 1);
    U32Vec *gpu_slack = KLY_NEW_ARRAY(U32Vec, mat_count ? mat_count : 1);
    uint8_t *gpu_texel = any_gpu ? KLY_NEW_ARRAY(uint8_t, (size_t)size * size) : NULL;
    uint8_t gpu_dummy = 0;
    if (!gpu_texel) gpu_texel = &gpu_dummy; /* written only for gpu materials */
    for (uint32_t ci = 0; ci < charts.len; ci++) {
        const Chart *c = &charts.data[ci];
        KlyVec3 tb, bb;
        axis_basis(c->axis, &tb, &bb);
        for (uint32_t k = 0; k < c->tri_count; k++) {
            uint32_t t = order.data[c->first_tri + k];
            KlyVec2 apx[3]; /* atlas texel coordinates */
            KlyVec3 sp[3], sn[3];
            KlyVec2 suv[3], suv1[3];
            KlyVec4 scol[3];
            for (int j = 0; j < 3; j++) {
                uint32_t v = mesh->indices[t * 3 + j];
                KlyVec3 p = P[v];
                float u = kly_v3_dot(p, tb), w = kly_v3_dot(p, bb);
                apx[j] = kly_v2((float)(c->x + ATLAS_PAD) + (u - c->umin) * density + 0.5f,
                                (float)(c->y + ATLAS_PAD) + (w - c->vmin) * density + 0.5f);
                sp[j] = p;
                sn[j] = mesh->normals ? mesh->normals[v] : g_axes[c->axis];
                suv[j] = mesh->uvs ? mesh->uvs[v] : kly_v2(0, 0);
                suv1[j] = mesh->uvs1 ? mesh->uvs1[v] : suv[j];
                scol[j] = mesh->colors ? mesh->colors[v] : kly_v4(1, 1, 1, 1);
                uint64_t key = ((uint64_t)ci << 32) | v;
                uint64_t at = kly_map_get_or(&vmap, key, 0);
                if (!at) {
                    kly_vec_push(&np, p);
                    kly_vec_push(&nn, sn[j]);
                    kly_vec_push(&nuv, kly_v2(apx[j].x * inv, apx[j].y * inv));
                    kly_vec_push(&ntan, kly_v4(tb.x, tb.y, tb.z, 1.0f));
                    at = np.len;
                    kly_map_set(&vmap, key, at);
                }
                kly_vec_push(blend_tri[t] ? &bidx : &nidx, (uint32_t)(at - 1));
            }
            /* rasterize the triangle over texel centres (half a texel of slack) */
            KlyVec3 fn = kly_v3_cross(kly_v3_sub(sp[1], sp[0]), kly_v3_sub(sp[2], sp[0]));
            fn = kly_v3_len2(fn) > 0 ? kly_v3_norm(fn) : g_axes[c->axis];
            KlyVec3 st, sb;
            source_frame(sp, suv, fn, &st, &sb);
            const KlyHlodAtlasMaterial *m = &mats[tri_mat[t]];
            float area2 = (apx[1].x - apx[0].x) * (apx[2].y - apx[0].y) - (apx[2].x - apx[0].x) * (apx[1].y - apx[0].y);
            /* the CPU's slack in barycentric units: texels with every weight >= -slack */
            float slack = 0.75f / KLY_MAX(sqrtf(fabsf(area2)), 1.0f);
            if (m->gpu) { /* recorded for the GPU bake (its shader over the factors baked below) */
                KlyAtlasBakeVertex bv[3];
                uint32_t first = gpu_verts.len;
                for (int j = 0; j < 3; j++) {
                    bv[j] = (KlyAtlasBakeVertex){ { apx[j].x * inv, apx[j].y * inv }, { sp[j].x, sp[j].y, sp[j].z },
                                                  { sn[j].x, sn[j].y, sn[j].z }, { tb.x, tb.y, tb.z, 1.0f }, { suv[j].x, suv[j].y },
                                                  { suv1[j].x, suv1[j].y }, { scol[j].x, scol[j].y, scol[j].z, scol[j].w },
                                                  { (float)(j == 0), (float)(j == 1), (float)(j == 2) }, first };
                    kly_vec_push(&gpu_verts, bv[j]);
                    kly_vec_push(&gpu_tris[tri_mat[t]], gpu_verts.len - 1);
                }
                /* The slack as geometry: the triangle whose corners sit at
                 * weights (1 + 2s, -s, -s), so the rasterizer covers exactly
                 * the texel centres the CPU's slack does (thin triangles
                 * included). Its corners carry those weights: fs_bake reads
                 * the source corners' attributes with the weights clamped,
                 * like the CPU. Drawn before every exact triangle, so slack
                 * never overwrites them. */
                if (fabsf(area2) >= 1e-9f) {
                    for (int j = 0; j < 3; j++) {
                        KlyAtlasBakeVertex sv = bv[j];
                        int jb = (j + 1) % 3, jc = (j + 2) % 3;
                        for (int a = 0; a < 2; a++)
                            sv.atlas[a] = (1.0f + 2.0f * slack) * bv[j].atlas[a] - slack * (bv[jb].atlas[a] + bv[jc].atlas[a]);
                        sv.bary[j] = 1.0f + 2.0f * slack;
                        sv.bary[jb] = sv.bary[jc] = -slack;
                        kly_vec_push(&gpu_verts, sv);
                        kly_vec_push(&gpu_slack[tri_mat[t]], gpu_verts.len - 1);
                    }
                }
            }
            float x0 = fminf(apx[0].x, fminf(apx[1].x, apx[2].x)), x1 = fmaxf(apx[0].x, fmaxf(apx[1].x, apx[2].x));
            float y0 = fminf(apx[0].y, fminf(apx[1].y, apx[2].y)), y1 = fmaxf(apx[0].y, fmaxf(apx[1].y, apx[2].y));
            for (int py = (int)floorf(y0 - 0.5f); py <= (int)ceilf(y1 + 0.5f); py++) {
                for (int px = (int)floorf(x0 - 0.5f); px <= (int)ceilf(x1 + 0.5f); px++) {
                    if (px < 0 || py < 0 || px >= (int)size || py >= (int)size) continue;
                    KlyVec2 q = kly_v2((float)px + 0.5f, (float)py + 0.5f);
                    float w0, w1, w2;
                    if (fabsf(area2) < 1e-9f) {
                        w0 = 1, w1 = w2 = 0;
                    } else {
                        w1 = ((q.x - apx[0].x) * (apx[2].y - apx[0].y) - (apx[2].x - apx[0].x) * (q.y - apx[0].y)) / area2;
                        w2 = ((apx[1].x - apx[0].x) * (q.y - apx[0].y) - (q.x - apx[0].x) * (apx[1].y - apx[0].y)) / area2;
                        w0 = 1 - w1 - w2;
                    }
                    /* inside, or within the slack of an edge (conservative: no cracks) */
                    if (w0 < -slack || w1 < -slack || w2 < -slack) continue;
                    Texel *tx = &tex[(size_t)py * size + (size_t)px];
                    bool inside = w0 >= 0 && w1 >= 0 && w2 >= 0;
                    if (tx->set && !inside) continue; /* slack never overwrites a covered texel */
                    float c0 = KLY_CLAMP(w0, 0.0f, 1.0f), c1 = KLY_CLAMP(w1, 0.0f, 1.0f), c2 = KLY_CLAMP(w2, 0.0f, 1.0f);
                    float cs = c0 + c1 + c2;
                    c0 /= cs, c1 /= cs, c2 /= cs;
                    KlyVec2 uv = kly_v2(suv[0].x * c0 + suv[1].x * c1 + suv[2].x * c2, suv[0].y * c0 + suv[1].y * c1 + suv[2].y * c2);
                    KlyVec2 uv1 = kly_v2(suv1[0].x * c0 + suv1[1].x * c1 + suv1[2].x * c2, suv1[0].y * c0 + suv1[1].y * c1 + suv1[2].y * c2);
                    KlyVec4 vc = kly_v4(scol[0].x * c0 + scol[1].x * c1 + scol[2].x * c2, scol[0].y * c0 + scol[1].y * c1 + scol[2].y * c2,
                                        scol[0].z * c0 + scol[1].z * c1 + scol[2].z * c2, scol[0].w * c0 + scol[1].w * c1 + scol[2].w * c2);
                    KlyVec3 ng = kly_v3_norm(kly_v3_add(kly_v3_add(kly_v3_scale(sn[0], c0), kly_v3_scale(sn[1], c1)), kly_v3_scale(sn[2], c2)));
                    if (!(kly_v3_len2(ng) > 0.5f)) ng = fn;
                    bake_texel(tx, m, uv, uv1, vc, ng, tb, st, sb, ng);
                    if (m->gpu) gpu_texel[(size_t)py * size + (size_t)px] |= 2;
                }
            }
        }
    }
    kly_map_free(&vmap);
    /* the alpha-blended triangles after the opaque ones: submesh 1, material 1 */
    KlyVec(KlySubmesh) subs = { 0 };
    kly_vec_push(&subs, ((KlySubmesh){ 0, nidx.len, 0 }));
    if (bidx.len) {
        kly_vec_push(&subs, ((KlySubmesh){ nidx.len, bidx.len, 1 }));
        out->blended = bidx.len / 3;
        for (uint32_t k = 0; k < bidx.len; k++) kly_vec_push(&nidx, bidx.data[k]);
    }
    kly_vec_free(&bidx);
    /* source triangles not baked (no material): their own vertices, material + 2 */
    uint32_t kept_mat = UINT32_MAX;
    KlyMap kmap = { 0 };
    for (uint32_t t = 0; t < tris; t++) {
        if (baked[t]) continue;
        if (tri_mat[t] != kept_mat) {
            kly_vec_push(&subs, ((KlySubmesh){ nidx.len, 0, tri_mat[t] + 2 }));
            kept_mat = tri_mat[t];
            out->kept++;
        }
        for (int j = 0; j < 3; j++) {
            uint32_t v = mesh->indices[t * 3 + j];
            uint64_t at = kly_map_get_or(&kmap, v, 0);
            if (!at) {
                kly_vec_push(&np, P[v]);
                kly_vec_push(&nn, mesh->normals ? mesh->normals[v] : kly_v3(0, 1, 0));
                kly_vec_push(&nuv, mesh->uvs ? mesh->uvs[v] : kly_v2(0, 0));
                kly_vec_push(&ntan, kly_v4(1, 0, 0, 1));
                at = np.len;
                kly_map_set(&kmap, v, at);
            }
            kly_vec_push(&nidx, (uint32_t)(at - 1));
        }
        kly_vec_last(&subs).index_count += 3;
    }
    kly_map_free(&kmap);
    /* images */
    if (any_gpu) {
        for (size_t i = 0; i < (size_t)size * size; i++) gpu_texel[i] |= tex[i].set ? 1 : 0;
        KlyHlodAtlasGpuBake *gb = KLY_NEW(KlyHlodAtlasGpuBake);
        KlyVec(uint32_t) gi = { 0 };
        KlyVec(KlySubmesh) gr = { 0 };
        for (uint32_t m = 0; m < mat_count; m++) {
            if (!gpu_tris[m].len) continue;
            kly_vec_push(&gr, ((KlySubmesh){ gi.len, gpu_tris[m].len, m }));
            kly_vec_foreach(uint32_t, k, &gpu_tris[m]) kly_vec_push(&gi, *k);
        }
        /* slack ranges after them, triangles in reverse (the rasterizer's
         * last write wins, so the first triangle's slack does, like the
         * CPU's) */
        uint32_t exact_ranges = gr.len;
        for (uint32_t m = mat_count; m-- > 0;) {
            if (!gpu_slack[m].len) continue;
            kly_vec_push(&gr, ((KlySubmesh){ gi.len, gpu_slack[m].len, m }));
            for (uint32_t k = gpu_slack[m].len / 3; k-- > 0;)
                for (int j = 0; j < 3; j++) kly_vec_push(&gi, gpu_slack[m].data[k * 3 + (uint32_t)j]);
        }
        gb->vertices = gpu_verts.data;
        gb->vertex_count = gpu_verts.len;
        gb->indices = gi.data;
        gb->index_count = gi.len;
        gb->ranges = gr.data;
        gb->range_count = exact_ranges;
        gb->slack_range_count = gr.len - exact_ranges;
        gb->texels = gpu_texel;
        memset(&gpu_verts, 0, sizeof gpu_verts); /* handed over */
        if (gb->index_count) {
            out->gpu = gb;
        } else {
            kly_free(gb->vertices), kly_free(gb->indices), kly_free(gb->ranges), kly_free(gb->texels), kly_free(gb);
        }
        gpu_texel = NULL;
    }
    kly_vec_free(&gpu_verts);
    for (uint32_t m = 0; m < mat_count; m++) kly_vec_free(&gpu_tris[m]), kly_vec_free(&gpu_slack[m]);
    kly_free(gpu_tris);
    kly_free(gpu_slack);
    if (gpu_texel != &gpu_dummy) kly_free(gpu_texel);
    dilate(tex, size);
    out->alpha_mask = false;
    out->alpha_cutoff = 0.5f;
    for (uint32_t m = 0; m < mat_count; m++)
        if (mats[m].desc.flags & KLY_RENDER_MATERIAL_ALPHA_MASK) {
            out->alpha_mask = true;
            if (mats[m].desc.alpha_cutoff > 0) out->alpha_cutoff = fminf(out->alpha_cutoff, mats[m].desc.alpha_cutoff);
        }
    /* emission: normalised by its largest value (RGBA8 keeps the hue, the scale the brightness) */
    float emax = 0;
    for (uint32_t i = 0; i < size * size; i++)
        if (tex[i].set)
            for (int k = 0; k < 3; k++) emax = fmaxf(emax, tex[i].emissive[k]);
    out->emissive_scale = emax > 1e-6f ? emax : 0.0f;
    uint8_t *top[4];
    for (int k = 0; k < 4; k++) top[k] = kly_alloc((size_t)size * size * 4);
    for (uint32_t i = 0; i < size * size; i++) {
        const Texel *t = &tex[i];
        for (int k = 0; k < 4; k++) {
            /* background (never covered): neutral values */
            top[0][i * 4 + k] = to_u8(t->set ? t->base[k] : (k == 3 ? 1.0f : 0.5f));
            top[1][i * 4 + k] = to_u8(t->set ? t->normal[k] : (k == 2 || k == 3 ? 1.0f : 0.5f));
            top[2][i * 4 + k] = to_u8(t->set ? t->orm[k] : (k == 0 || k == 3 ? 1.0f : k == 1 ? 1.0f : 0.0f));
            top[3][i * 4 + k] = to_u8(k == 3 ? 1.0f : t->set && emax > 1e-6f ? t->emissive[k] / emax : 0.0f);
        }
    }
    out->size = size;
    out->mip_count = kly_hiz_mip_count(size, size);
    out->mip_count = KLY_MIN(out->mip_count, 16u);
    out->base = build_mips(top[0], size, out->mip_count, out->mip_offset);
    out->normal = build_mips(top[1], size, out->mip_count, out->mip_offset);
    out->orm = build_mips(top[2], size, out->mip_count, out->mip_offset);
    if (out->emissive_scale > 0) out->emissive = build_mips(top[3], size, out->mip_count, out->mip_offset);
    for (int k = 0; k < 4; k++) kly_free(top[k]);
    out->density = density;
    /* the mesh, replaced */
    kly_free(mesh->positions);
    kly_free(mesh->normals);
    kly_free(mesh->uvs);
    kly_free(mesh->uvs1);
    kly_free(mesh->colors);
    kly_free(mesh->tangents);
    kly_free(mesh->indices);
    kly_free(mesh->submeshes);
    mesh->uvs1 = NULL; /* baked into the atlas */
    mesh->colors = NULL;
    mesh->vertex_count = np.len;
    mesh->positions = np.data;
    mesh->normals = nn.data;
    mesh->uvs = nuv.data;
    mesh->tangents = ntan.data;
    mesh->index_count = nidx.len;
    mesh->indices = nidx.data;
    mesh->submesh_count = subs.len;
    mesh->submeshes = subs.data;
    kly_free(tex);
    kly_free(tri_mat);
    kly_free(baked);
    kly_free(blend_tri);
    kly_free(axis);
    kly_free(nbr);
    kly_free(chart_of);
    kly_vec_free(&charts);
    kly_vec_free(&order);
    return true;
}

static void gpu_bake_free(KlyHlodAtlasGpuBake *b) {
    if (!b) return;
    kly_free(b->vertices);
    kly_free(b->indices);
    kly_free(b->ranges);
    kly_free(b->texels);
    kly_free(b);
}

void kly_hlod_atlas_free_gpu_record(KlyHlodAtlas *a) {
    gpu_bake_free(a->gpu);
    a->gpu = NULL;
}

void kly_hlod_atlas_free(KlyHlodAtlas *a) {
    kly_free(a->base);
    kly_free(a->normal);
    kly_free(a->orm);
    kly_free(a->emissive);
    gpu_bake_free(a->gpu);
    memset(a, 0, sizeof *a);
}

static void *dup(const void *p, size_t n) {
    if (!p || !n) return NULL;
    void *d = kly_alloc(n);
    memcpy(d, p, n);
    return d;
}

void kly_hlod_atlas_copy(KlyHlodAtlas *dst, const KlyHlodAtlas *src) {
    *dst = *src;
    if (!src->size) return;
    size_t bytes = (size_t)src->mip_offset[src->mip_count - 1] + 4; /* the last mip is 1x1 */
    dst->base = dup(src->base, bytes);
    dst->normal = dup(src->normal, bytes);
    dst->orm = dup(src->orm, bytes);
    dst->emissive = dup(src->emissive, bytes);
    if (src->gpu) {
        const KlyHlodAtlasGpuBake *g = src->gpu;
        KlyHlodAtlasGpuBake *c = KLY_NEW(KlyHlodAtlasGpuBake);
        *c = *g;
        c->vertices = dup(g->vertices, sizeof *g->vertices * g->vertex_count);
        c->indices = dup(g->indices, sizeof *g->indices * g->index_count);
        c->ranges = dup(g->ranges, sizeof *g->ranges * (g->range_count + g->slack_range_count));
        c->texels = dup(g->texels, (size_t)src->size * src->size);
        dst->gpu = c;
    }
}

/* Merges a GPU bake's mip 0 (float RGBA per texel: base, normal, ORM,
 * emission with coverage in alpha) into the atlas: the covered texels of
 * gpu triangles take it, then empty texels are dilated and the mips
 * rebuilt as the CPU bake does. Called by kly_hlod_atlas_bake_gpu. */
void render_atlas_gpu_merge(KlyHlodAtlas *a, const float *base, const float *normal, const float *orm, const float *emissive) {
    uint32_t size = a->size;
    size_t n = (size_t)size * size;
    Texel *tex = KLY_NEW_ARRAY(Texel, n);
    const uint8_t *gt = a->gpu->texels;
    float old_scale = a->emissive_scale;
    for (size_t i = 0; i < n; i++) {
        Texel *t = &tex[i];
        bool gpu = (gt[i] & 2) && emissive[i * 4 + 3] > 0.5f; /* drawn by a gpu triangle */
        t->set = (gt[i] & 1) || gpu;
        if (!t->set) continue;
        for (int k = 0; k < 4; k++) {
            if (gpu) {
                t->base[k] = base[i * 4 + k];
                t->normal[k] = normal[i * 4 + k];
                t->orm[k] = orm[i * 4 + k];
                t->emissive[k] = k == 3 ? 1.0f : fmaxf(emissive[i * 4 + k], 0.0f);
            } else { /* the CPU bake's values */
                t->base[k] = (float)a->base[i * 4 + k] / 255.0f;
                t->normal[k] = (float)a->normal[i * 4 + k] / 255.0f;
                t->orm[k] = (float)a->orm[i * 4 + k] / 255.0f;
                t->emissive[k] = k == 3 ? 1.0f : a->emissive ? (float)a->emissive[i * 4 + k] / 255.0f * old_scale : 0.0f;
            }
        }
    }
    dilate(tex, size);
    float emax = 0;
    for (size_t i = 0; i < n; i++)
        if (tex[i].set)
            for (int k = 0; k < 3; k++) emax = fmaxf(emax, tex[i].emissive[k]);
    uint8_t *top[4];
    for (int k = 0; k < 4; k++) top[k] = kly_alloc(n * 4);
    for (size_t i = 0; i < n; i++) {
        const Texel *t = &tex[i];
        for (int k = 0; k < 4; k++) {
            top[0][i * 4 + k] = to_u8(t->set ? t->base[k] : (k == 3 ? 1.0f : 0.5f));
            top[1][i * 4 + k] = to_u8(t->set ? t->normal[k] : (k == 2 || k == 3 ? 1.0f : 0.5f));
            top[2][i * 4 + k] = to_u8(t->set ? t->orm[k] : (k == 0 || k == 3 ? 1.0f : k == 1 ? 1.0f : 0.0f));
            top[3][i * 4 + k] = to_u8(k == 3 ? 1.0f : t->set && emax > 1e-6f ? t->emissive[k] / emax : 0.0f);
        }
    }
    kly_free(a->base);
    kly_free(a->normal);
    kly_free(a->orm);
    kly_free(a->emissive);
    a->emissive_scale = emax > 1e-6f ? emax : 0.0f;
    a->base = build_mips(top[0], size, a->mip_count, a->mip_offset);
    a->normal = build_mips(top[1], size, a->mip_count, a->mip_offset);
    a->orm = build_mips(top[2], size, a->mip_count, a->mip_offset);
    a->emissive = a->emissive_scale > 0 ? build_mips(top[3], size, a->mip_count, a->mip_offset) : NULL;
    for (int k = 0; k < 4; k++) kly_free(top[k]);
    kly_free(tex);
    gpu_bake_free(a->gpu);
    a->gpu = NULL;
    a->gpu_baked = true;
}
