/* CPU reference of cluster culling and the HiZ pyramid. shaders/cull.slang
 * and shaders/hiz.slang implement the same operations in the same order. */
#include "render_internal.h"

#include <math.h>

uint32_t kly_hiz_mip_count(uint32_t w, uint32_t h) {
    uint32_t m = 1, s = KLY_MAX(w, h);
    while (s > 1 && m < 16) {
        s >>= 1;
        m++;
    }
    return m;
}

void kly_hiz_build_cpu(const float *depth, uint32_t w, uint32_t h, KlyHizPyramid *out) {
    memset(out, 0, sizeof *out);
    out->width = w;
    out->height = h;
    out->mips = kly_hiz_mip_count(w, h);
    out->levels[0] = KLY_NEW_ARRAY(float, (size_t)w * h);
    memcpy(out->levels[0], depth, sizeof(float) * w * h);
    uint32_t pw = w, ph = h;
    for (uint32_t m = 1; m < out->mips; m++) {
        uint32_t cw = KLY_MAX(pw >> 1, 1u), ch = KLY_MAX(ph >> 1, 1u);
        float *dst = KLY_NEW_ARRAY(float, (size_t)cw * ch);
        const float *src = out->levels[m - 1];
        for (uint32_t y = 0; y < ch; y++) {
            for (uint32_t x = 0; x < cw; x++) {
                /* The last row/column also covers an odd source remainder. */
                uint32_t x0 = 2 * x, x1 = x == cw - 1 ? pw - 1 : KLY_MIN(2 * x + 1, pw - 1);
                uint32_t y0 = 2 * y, y1 = y == ch - 1 ? ph - 1 : KLY_MIN(2 * y + 1, ph - 1);
                float v = 0.0f;
                for (uint32_t sy = y0; sy <= y1; sy++) {
                    for (uint32_t sx = x0; sx <= x1; sx++) v = fmaxf(v, src[sy * pw + sx]);
                }
                dst[y * cw + x] = v;
            }
        }
        out->levels[m] = dst;
        pw = cw;
        ph = ch;
    }
}

void kly_hiz_free(KlyHizPyramid *p) {
    for (uint32_t m = 0; m < 16; m++) kly_free(p->levels[m]);
    memset(p, 0, sizeof *p);
}

static KlyVec3 xform(const KlyGpuInstance *in, KlyVec3 p) {
    return kly_v3(in->model[0][0] * p.x + in->model[0][1] * p.y + in->model[0][2] * p.z + in->model[0][3],
                  in->model[1][0] * p.x + in->model[1][1] * p.y + in->model[1][2] * p.z + in->model[1][3],
                  in->model[2][0] * p.x + in->model[2][1] * p.y + in->model[2][2] * p.z + in->model[2][3]);
}

static KlyVec3 xform_dir(const KlyGpuInstance *in, KlyVec3 d) {
    return kly_v3(in->model[0][0] * d.x + in->model[0][1] * d.y + in->model[0][2] * d.z,
                  in->model[1][0] * d.x + in->model[1][1] * d.y + in->model[1][2] * d.z,
                  in->model[2][0] * d.x + in->model[2][1] * d.y + in->model[2][2] * d.z);
}

/* HiZ test of a camera-relative AABB. True = possibly visible. */
static bool hiz_visible(const KlyCullView *v, const KlyHizPyramid *hiz, KlyVec3 bmin, KlyVec3 bmax) {
    float minx = 1, miny = 1, maxx = 0, maxy = 0, minz = 1;
    for (int i = 0; i < 8; i++) {
        KlyVec3 c = kly_v3(i & 1 ? bmax.x : bmin.x, i & 2 ? bmax.y : bmin.y, i & 4 ? bmax.z : bmin.z);
        KlyVec4 p = kly_mat4_mul_v4(v->view_proj, kly_v4(c.x, c.y, c.z, 1.0f));
        if (p.w <= 1e-4f) return true; /* crosses the camera plane */
        float x = p.x / p.w * 0.5f + 0.5f, y = p.y / p.w * 0.5f + 0.5f, z = p.z / p.w;
        minx = fminf(minx, x);
        miny = fminf(miny, y);
        maxx = fmaxf(maxx, x);
        maxy = fmaxf(maxy, y);
        minz = fminf(minz, z);
    }
    minx = fmaxf(minx, 0.0f);
    miny = fmaxf(miny, 0.0f);
    maxx = fminf(maxx, 1.0f);
    maxy = fminf(maxy, 1.0f);
    if (minx > maxx || miny > maxy) return false;
    int32_t w = (int32_t)v->hiz_width, h = (int32_t)v->hiz_height;
    int32_t x0 = KLY_CLAMP((int32_t)floorf(minx * (float)w), 0, w - 1);
    int32_t x1 = KLY_CLAMP((int32_t)floorf(maxx * (float)w), 0, w - 1);
    int32_t y0 = KLY_CLAMP((int32_t)floorf(miny * (float)h), 0, h - 1);
    int32_t y1 = KLY_CLAMP((int32_t)floorf(maxy * (float)h), 0, h - 1);
    uint32_t level = 0;
    while (level + 1 < v->hiz_mips && ((x1 >> level) - (x0 >> level) > 1 || (y1 >> level) - (y0 >> level) > 1)) level++;
    int32_t lw = KLY_MAX(w >> level, 1), lh = KLY_MAX(h >> level, 1);
    float far = 0.0f;
    /* Odd sizes fold their last row/column into the previous texel of the
     * next mip (see kly_hiz_build_cpu), so clamp both ends of the range. */
    for (int32_t y = KLY_MIN(y0 >> level, lh - 1); y <= KLY_MIN(y1 >> level, lh - 1); y++) {
        for (int32_t x = KLY_MIN(x0 >> level, lw - 1); x <= KLY_MIN(x1 >> level, lw - 1); x++)
            far = fmaxf(far, hiz->levels[level][y * lw + x]);
    }
    return minz <= far;
}

float kly_render_lod_scale(KlyMat4 proj, uint32_t height, float bias) {
    return fabsf(proj.m[5]) * (float)height * 0.5f * exp2f(-bias);
}

uint32_t kly_render_lod_select(const KlyZoneBatch *b, const KlyCullView *v, uint32_t item) {
    uint32_t lodw = b->item_lods ? b->item_lods[item] : KLY_ITEM_NO_LOD;
    if (lodw == KLY_ITEM_NO_LOD) return 0;
    const KlyGpuLodGroup *g = &b->lod_groups[lodw >> 2];
    const KlyGpuInstance *in = &b->instances[b->items[item].instance];
    KlyVec3 c = kly_v3_add(xform(in, kly_v3(g->center[0], g->center[1], g->center[2])), v->zone_offset);
    float dist = kly_v3_len(c) - g->radius * in->max_scale;
    uint32_t sel = 0;
    if (v->lod_scale > 0 && dist > 0)
        for (uint32_t l = 1; l < g->levels; l++)
            if (g->error[l - 1] * in->max_scale * v->lod_scale <= dist) sel = l;
    return sel;
}

/* The draw group of an item draws with a double-sided material. */
static bool item_double_sided(const KlyZoneBatch *b, uint32_t item) {
    for (uint32_t gi = 0; gi < b->group_count; gi++) {
        const KlyDrawGroup *g = &b->groups[gi];
        if (item >= g->first_item && item < g->first_item + g->item_count)
            return (g->pipeline_key & KLY_RENDER_MATERIAL_DOUBLE_SIDED) != 0;
    }
    return false;
}

bool kly_cull_item_cpu(const KlyZoneBatch *b, const KlyCullView *v, const KlyHizPyramid *hiz, uint32_t item,
                       float *margin) {
    const KlyDrawItem *it = &b->items[item];
    const KlyGpuCluster *c = &b->clusters[it->cluster];
    const KlyGpuInstance *in = &b->instances[it->instance];
    if (in->flags & KLY_GPU_INSTANCE_HIDDEN) {
        if (margin) *margin = INFINITY;
        return false;
    }
    if (b->item_lods && b->item_lods[item] != KLY_ITEM_NO_LOD && kly_render_lod_select(b, v, item) != (b->item_lods[item] & 3u)) {
        if (margin) *margin = INFINITY;
        return false; /* another level of the mesh is drawn */
    }
    KlyVec3 center = kly_v3_add(xform(in, kly_v3(c->center[0], c->center[1], c->center[2])), v->zone_offset);
    float radius = c->radius * in->max_scale;
    float m = INFINITY;
    bool visible = true;
    if (v->flags & KLY_CULL_FRUSTUM) {
        KlyFrustum f = kly_frustum_from_matrix(v->view_proj);
        for (int i = 0; i < 6; i++) {
            float d = kly_plane_distance(f.planes[i], center) + radius;
            m = fminf(m, d);
            if (d < 0.0f) visible = false;
        }
    }
    if (visible && (v->flags & KLY_CULL_CONE) && c->cone_cutoff < 1.0f && !item_double_sided(b, item)) {
        /* meshoptimizer's cone test with the camera at the origin (back
         * faces of double-sided materials are seen: no cone test). */
        KlyVec3 axis = kly_v3_norm(xform_dir(in, kly_v3(c->cone_axis[0], c->cone_axis[1], c->cone_axis[2])));
        if (kly_v3_dot(center, axis) >= c->cone_cutoff * kly_v3_len(center) + radius) visible = false;
    }
    if (visible && (v->flags & KLY_CULL_HIZ) && hiz) {
        KlyVec3 lo = kly_v3(INFINITY, INFINITY, INFINITY), hi = kly_v3(-INFINITY, -INFINITY, -INFINITY);
        for (int i = 0; i < 8; i++) {
            KlyVec3 p = kly_v3(i & 1 ? c->aabb_max[0] : c->aabb_min[0], i & 2 ? c->aabb_max[1] : c->aabb_min[1],
                               i & 4 ? c->aabb_max[2] : c->aabb_min[2]);
            p = kly_v3_add(xform(in, p), v->zone_offset);
            lo = kly_v3_min(lo, p);
            hi = kly_v3_max(hi, p);
        }
        visible = hiz_visible(v, hiz, lo, hi);
    }
    if (margin) *margin = m;
    return visible;
}
