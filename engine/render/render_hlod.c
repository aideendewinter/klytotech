/* HLOD baking: merge, weld, simplify (meshoptimizer), split by material.
 * Deterministic: meshoptimizer is deterministic for identical inputs and
 * every loop here runs in input order. */
#include "render_internal.h"

#include <math.h>
#include <meshoptimizer.h>

typedef struct HlodVertex {
    KlyVec3 p;
    KlyVec3 n;
    KlyVec2 uv;
    KlyVec2 uv1;   /* the second set (= uv without one) */
    KlyVec4 color; /* white without */
    uint32_t material;
} HlodVertex;

typedef KlyVec(HlodVertex) HlodVertVec;
typedef KlyVec(uint32_t) U32Vec;

static uint32_t sub_count(const KlyMeshData *m) { return m->submeshes ? m->submesh_count : 1; }
static KlySubmesh sub_at(const KlyMeshData *m, uint32_t i) {
    return m->submeshes ? m->submeshes[i] : (KlySubmesh){ 0, m->index_count, 0 };
}

static void gather(const KlyHlodDesc *d, HlodVertVec *verts, U32Vec *idx, bool *attrs) {
    *attrs = false;
    for (uint32_t s = 0; s < d->source_count; s++) {
        const KlyHlodSource *src = &d->sources[s];
        const KlyMeshData *m = &src->mesh;
        if (!m->positions || !m->indices) continue;
        *attrs |= m->uvs1 || m->colors;
        float nm[3][3];
        render_normal_matrix(src->transform, nm);
        uint32_t base = verts->len;
        for (uint32_t v = 0; v < m->vertex_count; v++) {
            KlyVec3 n = m->normals ? m->normals[v] : kly_v3(0, 1, 0);
            HlodVertex hv = {
                .p = kly_mat4_mul_point(src->transform, m->positions[v]),
                .n = kly_v3_norm(kly_v3(nm[0][0] * n.x + nm[0][1] * n.y + nm[0][2] * n.z,
                                        nm[1][0] * n.x + nm[1][1] * n.y + nm[1][2] * n.z,
                                        nm[2][0] * n.x + nm[2][1] * n.y + nm[2][2] * n.z)),
                .uv = m->uvs ? m->uvs[v] : kly_v2(0, 0),
                .material = UINT32_MAX,
            };
            hv.uv1 = m->uvs1 ? m->uvs1[v] : hv.uv;
            hv.color = m->colors ? m->colors[v] : kly_v4(1, 1, 1, 1);
            kly_vec_push(verts, hv);
        }
        /* A vertex shared by two submeshes becomes one copy per material, so
         * material borders are attribute seams the simplifier preserves. */
        for (uint32_t si = 0; si < sub_count(m); si++) {
            KlySubmesh sm = sub_at(m, si);
            for (uint32_t k = 0; k < sm.index_count; k++) {
                uint32_t v = m->indices[sm.first_index + k];
                if (v >= m->vertex_count) continue;
                uint32_t gv = base + v;
                if (verts->data[gv].material == UINT32_MAX) {
                    verts->data[gv].material = sm.material;
                } else if (verts->data[gv].material != sm.material) {
                    HlodVertex copy = verts->data[gv];
                    copy.material = sm.material;
                    kly_vec_push(verts, copy);
                    gv = verts->len - 1;
                }
                kly_vec_push(idx, gv);
            }
        }
    }
}

static KlyAabb bounds_of(const KlyVec3 *p, uint32_t n) {
    KlyAabb b = kly_aabb_empty();
    for (uint32_t i = 0; i < n; i++) kly_aabb_expand(&b, p[i]);
    return n ? b : (KlyAabb){ kly_v3(0, 0, 0), kly_v3(0, 0, 0) };
}

static bool near_face(float v, float lo, float hi, float eps) { return fabsf(v - lo) <= eps || fabsf(v - hi) <= eps; }

bool kly_hlod_bake(const KlyHlodDesc *d, KlyHlodMesh *out) {
    memset(out, 0, sizeof *out);
    HlodVertVec raw = { 0 };
    U32Vec raw_idx = { 0 };
    bool attrs;
    gather(d, &raw, &raw_idx, &attrs);
    out->error = d->base_error;
    if (raw_idx.len < 3) {
        /* Empty blocks contribute nothing. */
        kly_vec_free(&raw);
        kly_vec_free(&raw_idx);
        return true;
    }
    /* Weld identical vertices (position, normal, uv, material). */
    uint32_t *remap = KLY_NEW_ARRAY(uint32_t, raw.len);
    size_t unique = meshopt_generateVertexRemap(remap, raw_idx.data, raw_idx.len, raw.data, raw.len, sizeof(HlodVertex));
    HlodVertex *verts = KLY_NEW_ARRAY(HlodVertex, unique);
    uint32_t *idx = KLY_NEW_ARRAY(uint32_t, raw_idx.len);
    meshopt_remapVertexBuffer(verts, raw.data, raw.len, sizeof(HlodVertex), remap);
    meshopt_remapIndexBuffer(idx, raw_idx.data, raw_idx.len, remap);
    uint32_t icount = raw_idx.len, vcount = (uint32_t)unique;
    kly_vec_free(&raw);
    kly_vec_free(&raw_idx);

    float *pos = KLY_NEW_ARRAY(float, vcount * 3);
    float *attr = KLY_NEW_ARRAY(float, vcount * 5);
    KlyAabb box = kly_aabb_empty();
    for (uint32_t v = 0; v < vcount; v++) {
        memcpy(&pos[v * 3], &verts[v].p, sizeof(float) * 3);
        memcpy(&attr[v * 5], &verts[v].n, sizeof(float) * 3);
        memcpy(&attr[v * 5 + 3], &verts[v].uv, sizeof(float) * 2);
        kly_aabb_expand(&box, verts[v].p);
    }
    unsigned char *lock = NULL;
    if (d->lock_bounds) {
        lock = KLY_NEW_ARRAY(unsigned char, vcount);
        KlyVec3 ext = kly_v3_sub(d->bounds.max, d->bounds.min);
        float eps = 1e-4f * fmaxf(fmaxf(ext.x, ext.y), fmaxf(ext.z, 1.0f));
        for (uint32_t v = 0; v < vcount; v++) {
            KlyVec3 p = verts[v].p;
            lock[v] = near_face(p.x, d->bounds.min.x, d->bounds.max.x, eps) ||
                      near_face(p.y, d->bounds.min.y, d->bounds.max.y, eps) ||
                      near_face(p.z, d->bounds.min.z, d->bounds.max.z, eps);
        }
    }
    float ratio = d->target_ratio > 0 ? fminf(d->target_ratio, 1.0f) : 0.25f;
    float extent = kly_v3_len(kly_v3_sub(box.max, box.min));
    float target_error = d->target_error > 0 ? d->target_error : 0.01f * extent;
    size_t target = (size_t)(icount * ratio) / 3 * 3;
    static const float weights[5] = { 0.5f, 0.5f, 0.5f, 0.1f, 0.1f };
    uint32_t *simp = KLY_NEW_ARRAY(uint32_t, icount);
    float result_error = 0;
    size_t scount = meshopt_simplifyWithAttributes(simp, idx, icount, pos, vcount, sizeof(float) * 3, attr,
                                                   sizeof(float) * 5, weights, 5, lock, target, target_error,
                                                   meshopt_SimplifyErrorAbsolute, &result_error);
    meshopt_optimizeVertexCache(simp, simp, scount, vcount);

    /* Split by material (stable), then compact vertices in first-use order. */
    uint32_t tris = (uint32_t)scount / 3;
    uint32_t nmat = 0;
    for (uint32_t v = 0; v < vcount; v++) nmat = KLY_MAX(nmat, verts[v].material + 1);
    uint32_t *order = KLY_NEW_ARRAY(uint32_t, scount ? scount : 1);
    KlyVec(KlySubmesh) subs = { 0 };
    uint32_t written = 0;
    for (uint32_t mat = 0; mat < nmat; mat++) {
        uint32_t first = written;
        for (uint32_t t = 0; t < tris; t++) {
            if (verts[simp[t * 3]].material != mat) continue;
            memcpy(&order[written], &simp[t * 3], sizeof(uint32_t) * 3);
            written += 3;
        }
        if (written > first) kly_vec_push(&subs, ((KlySubmesh){ first, written - first, mat }));
    }
    uint32_t *vmap = KLY_NEW_ARRAY(uint32_t, vcount);
    for (uint32_t v = 0; v < vcount; v++) vmap[v] = UINT32_MAX;
    uint32_t outv = 0;
    for (uint32_t i = 0; i < written; i++) {
        if (vmap[order[i]] == UINT32_MAX) vmap[order[i]] = outv++;
    }
    out->vertex_count = outv;
    out->positions = KLY_NEW_ARRAY(KlyVec3, outv ? outv : 1);
    out->normals = KLY_NEW_ARRAY(KlyVec3, outv ? outv : 1);
    out->uvs = KLY_NEW_ARRAY(KlyVec2, outv ? outv : 1);
    if (attrs) { /* a source had a second UV set or colours: carried for the atlas bake */
        out->uvs1 = KLY_NEW_ARRAY(KlyVec2, outv ? outv : 1);
        out->colors = KLY_NEW_ARRAY(KlyVec4, outv ? outv : 1);
    }
    for (uint32_t v = 0; v < vcount; v++) {
        if (vmap[v] == UINT32_MAX) continue;
        out->positions[vmap[v]] = verts[v].p;
        out->normals[vmap[v]] = verts[v].n;
        out->uvs[vmap[v]] = verts[v].uv;
        if (attrs) out->uvs1[vmap[v]] = verts[v].uv1, out->colors[vmap[v]] = verts[v].color;
    }
    out->index_count = written;
    out->indices = KLY_NEW_ARRAY(uint32_t, written ? written : 1);
    for (uint32_t i = 0; i < written; i++) out->indices[i] = vmap[order[i]];
    out->submesh_count = subs.len;
    out->submeshes = KLY_NEW_ARRAY(KlySubmesh, subs.len ? subs.len : 1);
    memcpy(out->submeshes, subs.data, sizeof(KlySubmesh) * subs.len);
    out->error = d->base_error + result_error;
    out->bounds = bounds_of(out->positions, outv);

    kly_vec_free(&subs);
    kly_free(vmap);
    kly_free(order);
    kly_free(simp);
    kly_free(lock);
    kly_free(attr);
    kly_free(pos);
    kly_free(idx);
    kly_free(verts);
    kly_free(remap);
    return true;
}

KlyMeshData kly_hlod_mesh_view(const KlyHlodMesh *m) {
    return (KlyMeshData){
        .positions = m->positions,
        .normals = m->normals,
        .uvs = m->uvs,
        .tangents = m->tangents,
        .uvs1 = m->uvs1,
        .colors = m->colors,
        .vertex_count = m->vertex_count,
        .indices = m->indices,
        .index_count = m->index_count,
        .submeshes = m->submeshes,
        .submesh_count = m->submesh_count,
    };
}

bool kly_hlod_bake_parent(const KlyHlodMesh *children, uint32_t count, const KlyHlodDesc *opts, KlyHlodMesh *out) {
    KlyHlodSource *src = KLY_NEW_ARRAY(KlyHlodSource, count ? count : 1);
    float base = 0;
    for (uint32_t i = 0; i < count; i++) {
        src[i] = (KlyHlodSource){ kly_hlod_mesh_view(&children[i]), kly_mat4_identity() };
        base = fmaxf(base, children[i].error);
    }
    KlyHlodDesc d = opts ? *opts : (KlyHlodDesc){ 0 };
    d.sources = src;
    d.source_count = count;
    /* Parents are at least as coarse as their worst child. */
    d.base_error = fmaxf(d.base_error, base);
    bool ok = kly_hlod_bake(&d, out);
    kly_free(src);
    return ok;
}

void kly_hlod_mesh_free(KlyHlodMesh *m) {
    kly_free(m->positions);
    kly_free(m->normals);
    kly_free(m->uvs);
    kly_free(m->uvs1);
    kly_free(m->colors);
    kly_free(m->tangents);
    kly_free(m->indices);
    kly_free(m->submeshes);
    memset(m, 0, sizeof *m);
}

uint64_t kly_hlod_mesh_hash(const KlyHlodMesh *m) {
    uint64_t h = kly_hash_bytes(m->positions, sizeof(KlyVec3) * m->vertex_count, 0x686c6f64ull);
    h = kly_hash_bytes(m->normals, sizeof(KlyVec3) * m->vertex_count, h);
    h = kly_hash_bytes(m->uvs, sizeof(KlyVec2) * m->vertex_count, h);
    if (m->tangents) h = kly_hash_bytes(m->tangents, sizeof(KlyVec4) * m->vertex_count, h);
    h = kly_hash_bytes(m->indices, sizeof(uint32_t) * m->index_count, h);
    h = kly_hash_bytes(m->submeshes, sizeof(KlySubmesh) * m->submesh_count, h);
    return kly_hash_bytes(&m->error, sizeof m->error, h);
}

float kly_hlod_projected_error(float error, float distance, float fov_y, float viewport_height) {
    if (distance <= 0.0f) return INFINITY;
    return error * viewport_height / (2.0f * distance * tanf(fov_y * 0.5f));
}

int kly_hlod_select(const float *errors, uint32_t n, float distance, float fov_y, float height, float threshold_px) {
    for (uint32_t i = n; i-- > 0;) {
        if (kly_hlod_projected_error(errors[i], distance, fov_y, height) <= threshold_px) return (int)i;
    }
    return -1;
}
