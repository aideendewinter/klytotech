/* Cook-time zone batching: instancing, per-material merging, clusters,
 * draw groups and the relocatable batch blob. See render.h. */
#include "render_internal.h"

#include <math.h>
#include <meshoptimizer.h>

#define BATCH_MAGIC 0x4842594bu /* "KYBH" */
#define BATCH_VERSION 1u

/* ---- Shared helpers ------------------------------------------------------ */

static int16_t snorm16(float v) {
    v = fminf(fmaxf(v, -1.0f), 1.0f);
    return (int16_t)lrintf(v * 32767.0f);
}

uint32_t render_oct_encode(KlyVec3 n) {
    float l1 = fabsf(n.x) + fabsf(n.y) + fabsf(n.z);
    if (l1 <= 0.0f) return 0;
    float x = n.x / l1, y = n.y / l1;
    if (n.z < 0.0f) {
        float ox = (1.0f - fabsf(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        float oy = (1.0f - fabsf(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = ox;
        y = oy;
    }
    return (uint32_t)(uint16_t)snorm16(x) | ((uint32_t)(uint16_t)snorm16(y) << 16);
}

KlyVec3 render_oct_decode(uint32_t p) {
    float x = (float)(int16_t)(p & 0xffff) / 32767.0f, y = (float)(int16_t)(p >> 16) / 32767.0f;
    float z = 1.0f - fabsf(x) - fabsf(y);
    if (z < 0.0f) {
        float ox = (1.0f - fabsf(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        float oy = (1.0f - fabsf(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = ox;
        y = oy;
    }
    return kly_v3_norm(kly_v3(x, y, z));
}

void render_normal_matrix(KlyMat4 m, float out[3][3]) {
    KlyMat4 inv = kly_mat4_inverse(m);
    /* (M^-1)^T: row r of the result is column r of the inverse. */
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) out[r][c] = inv.m[r * 4 + c];
    }
}

float render_max_scale(KlyMat4 m) {
    float s = 0;
    for (int c = 0; c < 3; c++) {
        KlyVec3 col = kly_v3(m.m[c * 4 + 0], m.m[c * 4 + 1], m.m[c * 4 + 2]);
        s = fmaxf(s, kly_v3_len(col));
    }
    return s;
}

float render_det3(KlyMat4 m) {
    KlyVec3 c0 = kly_v3(m.m[0], m.m[1], m.m[2]), c1 = kly_v3(m.m[4], m.m[5], m.m[6]), c2 = kly_v3(m.m[8], m.m[9], m.m[10]);
    return kly_v3_dot(c0, kly_v3_cross(c1, c2));
}

static void instance_from(KlyMat4 m, uint32_t entity, KlyGpuInstance *out) {
    memset(out, 0, sizeof *out);
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 4; c++) out->model[r][c] = m.m[c * 4 + r];
    }
    render_normal_matrix(m, out->normal);
    out->entity = entity;
    out->max_scale = render_max_scale(m);
}

/* ---- Building ------------------------------------------------------------- */

typedef KlyVec(KlyGpuVertex) VertVec;
typedef KlyVec(uint32_t) U32Vec;
typedef KlyVec(float) FloatVec;

typedef struct Cook {
    const KlyZoneCookDesc *d;
    VertVec verts;
    U32Vec indices;
    KlyVec(KlyGpuCluster) clusters;
    KlyVec(KlyGpuInstance) instances;
    KlyVec(uint64_t) guids;
    KlyVec(KlyDrawItem) items;
    KlyVec(KlyDrawGroup) groups;
    KlyVec(KlyDrawIndexedIndirect) draws;
    KlyVec(KlyEntityRange) ranges;
    uint32_t max_v, max_t;
} Cook;

static uint32_t submesh_count(const KlyMeshData *m) { return m->submeshes ? m->submesh_count : 1; }

static KlySubmesh submesh_at(const KlyMeshData *m, uint32_t i) {
    if (m->submeshes) return m->submeshes[i];
    return (KlySubmesh){ 0, m->index_count, 0 };
}

static uint32_t pipeline_key(const Cook *c, uint32_t material) {
    if (material < c->d->material_count) return c->d->materials[material].flags & KLY_RENDER_MATERIAL_PIPELINE_MASK;
    return 0;
}

/* A mirroring transform (negative determinant) flips the tangent frame's
 * handedness; pre-transformed vertices carry that in tangent_sign. */
static KlyGpuVertex encode_vertex(const KlyMeshData *m, uint32_t v, const KlyMat4 *xf, const float nm[3][3], bool mirror) {
    KlyVec3 p = m->positions[v];
    KlyVec3 n = m->normals ? m->normals[v] : kly_v3(0, 1, 0);
    KlyVec4 t4 = m->tangents ? m->tangents[v] : kly_v4(1, 0, 0, 1);
    KlyVec3 t = kly_v3(t4.x, t4.y, t4.z);
    if (xf) {
        p = kly_mat4_mul_point(*xf, p);
        n = kly_v3(nm[0][0] * n.x + nm[0][1] * n.y + nm[0][2] * n.z, nm[1][0] * n.x + nm[1][1] * n.y + nm[1][2] * n.z,
                   nm[2][0] * n.x + nm[2][1] * n.y + nm[2][2] * n.z);
        t = kly_mat4_mul_dir(*xf, t);
    }
    KlyVec2 uv = m->uvs ? m->uvs[v] : kly_v2(0, 0);
    return (KlyGpuVertex){
        .px = p.x, .py = p.y, .pz = p.z,
        .normal = render_oct_encode(kly_v3_norm(n)),
        .tangent = render_oct_encode(kly_v3_norm(t)),
        .u = uv.x, .v = uv.y,
        .tangent_sign = (t4.w < 0.0f) != mirror ? 1u : 0u,
    };
}

/* Splits triangles (indices relative to `pos`) into clusters appended to the
 * cook; indices are stored absolute (+ vertex_base). */
static void build_clusters(Cook *c, const float *pos, uint32_t vcount, const uint32_t *idx, uint32_t icount,
                           uint32_t vertex_base, uint32_t *out_first, uint32_t *out_count) {
    size_t max_m = meshopt_buildMeshletsBound(icount, c->max_v, c->max_t);
    struct meshopt_Meshlet *ml = KLY_NEW_ARRAY(struct meshopt_Meshlet, max_m ? max_m : 1);
    unsigned int *mv = KLY_NEW_ARRAY(unsigned int, max_m * c->max_v + 1);
    unsigned char *mt = KLY_NEW_ARRAY(unsigned char, max_m * c->max_t * 3 + 1);
    size_t n = meshopt_buildMeshlets(ml, mv, mt, idx, icount, pos, vcount, sizeof(float) * 3, c->max_v, c->max_t, 0.25f);
    *out_first = c->clusters.len;
    *out_count = (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        const struct meshopt_Meshlet *m = &ml[i];
        struct meshopt_Bounds b = meshopt_computeMeshletBounds(&mv[m->vertex_offset], &mt[m->triangle_offset],
                                                               m->triangle_count, pos, vcount, sizeof(float) * 3);
        KlyGpuCluster cl = {
            .center = { b.center[0], b.center[1], b.center[2] },
            .radius = b.radius,
            .first_index = c->indices.len,
            .index_count = m->triangle_count * 3,
            .cone_axis = { b.cone_axis[0], b.cone_axis[1], b.cone_axis[2] },
            .cone_cutoff = b.cone_cutoff,
        };
        KlyAabb box = kly_aabb_empty();
        for (uint32_t k = 0; k < m->triangle_count * 3; k++) {
            uint32_t local = mv[m->vertex_offset + mt[m->triangle_offset + k]];
            kly_vec_push(&c->indices, vertex_base + local);
            kly_aabb_expand(&box, kly_v3(pos[local * 3], pos[local * 3 + 1], pos[local * 3 + 2]));
        }
        memcpy(cl.aabb_min, &box.min, sizeof cl.aabb_min);
        memcpy(cl.aabb_max, &box.max, sizeof cl.aabb_max);
        kly_vec_push(&c->clusters, cl);
    }
    kly_free(ml);
    kly_free(mv);
    kly_free(mt);
}

typedef struct GroupKey { uint32_t pipeline_key, material; } GroupKey;

static bool validate(const KlyZoneCookDesc *d) {
    for (uint32_t i = 0; i < d->mesh_count; i++) {
        const KlyMeshData *m = &d->meshes[i].data;
        if (!m->positions || !m->indices || m->index_count % 3) {
            kly_log_error("render: cook mesh %u is incomplete", i);
            return false;
        }
        for (uint32_t k = 0; k < m->index_count; k++) {
            if (m->indices[k] >= m->vertex_count) {
                kly_log_error("render: cook mesh %u index %u out of range", i, k);
                return false;
            }
        }
        for (uint32_t s = 0; s < submesh_count(m); s++) {
            KlySubmesh sm = submesh_at(m, s);
            if ((uint64_t)sm.first_index + sm.index_count > m->index_count || sm.index_count % 3) {
                kly_log_error("render: cook mesh %u submesh %u out of range", i, s);
                return false;
            }
        }
    }
    for (uint32_t i = 0; i < d->instance_count; i++) {
        if (d->instances[i].mesh >= d->mesh_count) {
            kly_log_error("render: cook instance %u refers to missing mesh", i);
            return false;
        }
    }
    return true;
}

/* Merged geometry of one group: every submesh with this material of every
 * single-use mesh, pre-transformed, in instance order. */
static void cook_merged(Cook *c, const bool *instanced, uint32_t material, KlyDrawGroup *g, uint32_t *remap) {
    const KlyZoneCookDesc *d = c->d;
    VertVec tv = { 0 };
    U32Vec ti = { 0 };
    KlyVec(KlyEntityRange) tr = { 0 };
    for (uint32_t i = 0; i < d->instance_count; i++) {
        const KlyCookInstance *in = &d->instances[i];
        if (instanced[in->mesh]) continue;
        const KlyMeshData *m = &d->meshes[in->mesh].data;
        float nm[3][3];
        render_normal_matrix(in->transform, nm);
        /* Mirrored instances keep the front-face convention by reversing
         * every triangle (merged geometry is pre-transformed). */
        bool mirror = render_det3(in->transform) < 0.0f;
        for (uint32_t s = 0; s < submesh_count(m); s++) {
            KlySubmesh sm = submesh_at(m, s);
            if (sm.material != material || sm.index_count == 0) continue;
            uint32_t first = tv.len;
            for (uint32_t k = 0; k < sm.index_count; k++) {
                uint32_t kk = mirror ? k - k % 3 + (2 - k % 3) : k;
                uint32_t v = m->indices[sm.first_index + kk];
                if (remap[v] == UINT32_MAX || remap[v] < first) {
                    remap[v] = tv.len;
                    kly_vec_push(&tv, encode_vertex(m, v, &in->transform, nm, mirror));
                }
                kly_vec_push(&ti, remap[v]);
            }
            for (uint32_t k = 0; k < sm.index_count; k++) remap[m->indices[sm.first_index + k]] = UINT32_MAX;
            kly_vec_push(&tr, ((KlyEntityRange){ first, tv.len - first, in->entity_guid }));
        }
    }
    if (ti.len) {
        uint32_t base = c->verts.len;
        for (uint32_t k = 0; k < tv.len; k++) kly_vec_push(&c->verts, tv.data[k]);
        for (uint32_t k = 0; k < tr.len; k++) {
            KlyEntityRange r = tr.data[k];
            r.first_vertex += base;
            kly_vec_push(&c->ranges, r);
        }
        float *pos = KLY_NEW_ARRAY(float, tv.len * 3);
        for (uint32_t k = 0; k < tv.len; k++) {
            pos[k * 3] = tv.data[k].px;
            pos[k * 3 + 1] = tv.data[k].py;
            pos[k * 3 + 2] = tv.data[k].pz;
        }
        uint32_t inst = c->instances.len;
        KlyGpuInstance gi;
        instance_from(kly_mat4_identity(), c->guids.len, &gi);
        kly_vec_push(&c->instances, gi);
        kly_vec_push(&c->guids, 0);
        uint32_t first_index = c->indices.len, cf, cn;
        build_clusters(c, pos, tv.len, ti.data, ti.len, base, &cf, &cn);
        for (uint32_t k = 0; k < cn; k++) kly_vec_push(&c->items, ((KlyDrawItem){ cf + k, inst }));
        kly_vec_push(&c->draws, ((KlyDrawIndexedIndirect){ c->indices.len - first_index, 1, first_index, 0, inst }));
        g->draw_count++;
        kly_free(pos);
    }
    kly_vec_free(&tv);
    kly_vec_free(&ti);
    kly_vec_free(&tr);
}

bool kly_zone_cook(const KlyZoneCookDesc *d, KlyZoneBatch *out);

static bool pack(Cook *c, uint32_t merged, uint32_t inst_meshes, KlyZoneBatch *out);

bool kly_zone_cook(const KlyZoneCookDesc *d, KlyZoneBatch *out) {
    memset(out, 0, sizeof *out);
    if (!validate(d)) return false;
    Cook c = { .d = d };
    c.max_t = d->cluster_triangles ? KLY_MIN(d->cluster_triangles, 512u) & ~3u : 128;
    c.max_v = d->cluster_vertices ? KLY_MIN(d->cluster_vertices, 255u) : 128;
    if (c.max_t < 4) c.max_t = 4;
    if (c.max_v < 3) c.max_v = 3;
    uint32_t threshold = d->instancing_threshold ? d->instancing_threshold : 2;

    uint32_t *uses = KLY_NEW_ARRAY(uint32_t, d->mesh_count ? d->mesh_count : 1);
    uint32_t *mirrored = KLY_NEW_ARRAY(uint32_t, d->mesh_count ? d->mesh_count : 1);
    bool *instanced = KLY_NEW_ARRAY(bool, d->mesh_count ? d->mesh_count : 1);
    bool *inst_mirror = KLY_NEW_ARRAY(bool, d->instance_count ? d->instance_count : 1);
    for (uint32_t i = 0; i < d->instance_count; i++) {
        uses[d->instances[i].mesh]++;
        inst_mirror[i] = render_det3(d->instances[i].transform) < 0.0f;
        mirrored[d->instances[i].mesh] += inst_mirror[i];
    }
    uint32_t max_vc = 1, merged = 0, inst_meshes = 0;
    for (uint32_t m = 0; m < d->mesh_count; m++) {
        instanced[m] = uses[m] >= threshold;
        if (uses[m]) {
            if (instanced[m]) inst_meshes++;
            else merged++;
        }
        max_vc = KLY_MAX(max_vc, d->meshes[m].data.vertex_count);
    }
    /* Groups: distinct (pipeline key, material) in use, sorted. */
    KlyVec(GroupKey) keys = { 0 };
    for (uint32_t m = 0; m < d->mesh_count; m++) {
        if (!uses[m]) continue;
        const KlyMeshData *md = &d->meshes[m].data;
        /* Instanced meshes drawn mirrored get their own (flipped) groups;
         * merged geometry is un-mirrored at merge time. */
        bool plain = !instanced[m] || mirrored[m] < uses[m], flip = instanced[m] && mirrored[m] > 0;
        for (uint32_t s = 0; s < submesh_count(md); s++) {
            uint32_t mat = submesh_at(md, s).material;
            for (int f = 0; f < 2; f++) {
                if (!(f ? flip : plain)) continue;
                GroupKey k = { pipeline_key(&c, mat) | (f ? KLY_RENDER_GROUP_FLIP_WINDING : 0u), mat };
                bool found = false;
                kly_vec_foreach(GroupKey, it, &keys) found |= it->material == k.material && it->pipeline_key == k.pipeline_key;
                if (found) continue;
                uint32_t at = 0;
                while (at < keys.len && (keys.data[at].pipeline_key < k.pipeline_key ||
                                         (keys.data[at].pipeline_key == k.pipeline_key && keys.data[at].material < k.material)))
                    at++;
                kly_vec_insert_at(&keys, at, k);
            }
        }
    }
    uint32_t *remap = KLY_NEW_ARRAY(uint32_t, max_vc);
    for (uint32_t k = 0; k < max_vc; k++) remap[k] = UINT32_MAX;
    uint32_t *mesh_vbase = KLY_NEW_ARRAY(uint32_t, d->mesh_count ? d->mesh_count : 1);
    uint32_t *mesh_ibase = KLY_NEW_ARRAY(uint32_t, d->mesh_count ? d->mesh_count : 1);
    for (uint32_t m = 0; m < d->mesh_count; m++) mesh_vbase[m] = mesh_ibase[m] = UINT32_MAX;
    /* Clusters of an instanced submesh are shared by its plain and flipped
     * groups: (first cluster, count, first index, index count) per submesh. */
    uint32_t *sub_base = KLY_NEW_ARRAY(uint32_t, d->mesh_count + 1);
    for (uint32_t m = 0; m < d->mesh_count; m++) sub_base[m + 1] = sub_base[m] + submesh_count(&d->meshes[m].data);
    uint32_t (*sub_clusters)[4] = kly_alloc(sizeof(uint32_t[4]) * (sub_base[d->mesh_count] ? sub_base[d->mesh_count] : 1));
    for (uint32_t k = 0; k < sub_base[d->mesh_count]; k++) sub_clusters[k][0] = UINT32_MAX;

    for (uint32_t gi = 0; gi < keys.len; gi++) {
        KlyDrawGroup g = { keys.data[gi].pipeline_key, keys.data[gi].material, c.items.len, 0, c.draws.len, 0 };
        bool flip_group = (g.pipeline_key & KLY_RENDER_GROUP_FLIP_WINDING) != 0;
        if (!flip_group) cook_merged(&c, instanced, g.material, &g, remap);
        /* Instanced meshes: mesh-space geometry once, instances once, then
         * clusters per submesh of this material. */
        for (uint32_t m = 0; m < d->mesh_count; m++) {
            if (!instanced[m] || !uses[m]) continue;
            /* instances of the mesh: plain ones first, then mirrored */
            uint32_t n_plain = uses[m] - mirrored[m];
            uint32_t n = flip_group ? mirrored[m] : n_plain;
            if (!n) continue;
            const KlyMeshData *md = &d->meshes[m].data;
            for (uint32_t s = 0; s < submesh_count(md); s++) {
                KlySubmesh sm = submesh_at(md, s);
                if (sm.material != g.material || sm.index_count == 0) continue;
                if (mesh_vbase[m] == UINT32_MAX) {
                    mesh_vbase[m] = c.verts.len;
                    for (uint32_t v = 0; v < md->vertex_count; v++) kly_vec_push(&c.verts, encode_vertex(md, v, NULL, NULL, false));
                    mesh_ibase[m] = c.instances.len;
                    for (int pass = 0; pass < 2; pass++) {
                        for (uint32_t i = 0; i < d->instance_count; i++) {
                            if (d->instances[i].mesh != m || inst_mirror[i] != (pass == 1)) continue;
                            KlyGpuInstance inst;
                            instance_from(d->instances[i].transform, c.guids.len, &inst);
                            kly_vec_push(&c.instances, inst);
                            kly_vec_push(&c.guids, d->instances[i].entity_guid);
                        }
                    }
                }
                uint32_t *sc = sub_clusters[sub_base[m] + s];
                if (sc[0] == UINT32_MAX) {
                    uint32_t first_index = c.indices.len, cf, cn;
                    build_clusters(&c, &md->positions[0].x, md->vertex_count, md->indices + sm.first_index, sm.index_count,
                                   mesh_vbase[m], &cf, &cn);
                    sc[0] = cf;
                    sc[1] = cn;
                    sc[2] = first_index;
                    sc[3] = c.indices.len - first_index;
                }
                uint32_t ibase = mesh_ibase[m] + (flip_group ? n_plain : 0);
                for (uint32_t i = 0; i < n; i++) {
                    for (uint32_t k = 0; k < sc[1]; k++) kly_vec_push(&c.items, ((KlyDrawItem){ sc[0] + k, ibase + i }));
                }
                kly_vec_push(&c.draws, ((KlyDrawIndexedIndirect){ sc[3], n, sc[2], 0, ibase }));
                g.draw_count++;
            }
        }
        g.item_count = c.items.len - g.first_item;
        kly_vec_push(&c.groups, g);
    }
    kly_free(remap);
    kly_free(mesh_vbase);
    kly_free(mesh_ibase);
    kly_free(sub_base);
    kly_free(sub_clusters);
    kly_free(uses);
    kly_free(mirrored);
    kly_free(inst_mirror);
    kly_free(instanced);
    kly_vec_free(&keys);
    bool ok = pack(&c, merged, inst_meshes, out);
    kly_vec_free(&c.verts);
    kly_vec_free(&c.indices);
    kly_vec_free(&c.clusters);
    kly_vec_free(&c.instances);
    kly_vec_free(&c.guids);
    kly_vec_free(&c.items);
    kly_vec_free(&c.groups);
    kly_vec_free(&c.draws);
    kly_vec_free(&c.ranges);
    return ok;
}

/* ---- Blob ------------------------------------------------------------------------ */

enum { S_VERTS, S_INDICES, S_CLUSTERS, S_INSTANCES, S_GUIDS, S_ITEMS, S_GROUPS, S_DRAWS, S_RANGES, S_COUNT };
static const uint32_t g_elem_size[S_COUNT] = {
    sizeof(KlyGpuVertex), 4, sizeof(KlyGpuCluster), sizeof(KlyGpuInstance), 8,
    sizeof(KlyDrawItem), sizeof(KlyDrawGroup), sizeof(KlyDrawIndexedIndirect), sizeof(KlyEntityRange),
};

typedef struct BatchHeader {
    uint32_t magic, version;
    uint32_t counts[S_COUNT];
    uint32_t merged_mesh_count, instanced_mesh_count;
    float bounds[6];
    uint64_t offsets[S_COUNT];
    uint64_t total;
} BatchHeader;

static bool bind_views(const uint8_t *blob, size_t size, KlyZoneBatch *out) {
    if (size < sizeof(BatchHeader) || ((uintptr_t)blob & 15)) return false;
    BatchHeader h;
    memcpy(&h, blob, sizeof h);
    if (h.magic != BATCH_MAGIC || h.version != BATCH_VERSION || h.total != size) return false;
    const void *p[S_COUNT];
    for (int s = 0; s < S_COUNT; s++) {
        uint64_t end = h.offsets[s] + (uint64_t)h.counts[s] * g_elem_size[s];
        if (h.offsets[s] > size || end > size || (h.offsets[s] & 15)) return false;
        p[s] = blob + h.offsets[s];
    }
    out->blob = (void *)blob;
    out->blob_size = size;
    out->vertices = p[S_VERTS];
    out->vertex_count = h.counts[S_VERTS];
    out->indices = p[S_INDICES];
    out->index_count = h.counts[S_INDICES];
    out->clusters = p[S_CLUSTERS];
    out->cluster_count = h.counts[S_CLUSTERS];
    out->instances = p[S_INSTANCES];
    out->instance_count = h.counts[S_INSTANCES];
    out->instance_guids = p[S_GUIDS];
    out->items = p[S_ITEMS];
    out->item_count = h.counts[S_ITEMS];
    out->groups = p[S_GROUPS];
    out->group_count = h.counts[S_GROUPS];
    out->draws = p[S_DRAWS];
    out->draw_count = h.counts[S_DRAWS];
    out->entity_ranges = p[S_RANGES];
    out->entity_range_count = h.counts[S_RANGES];
    out->merged_mesh_count = h.merged_mesh_count;
    out->instanced_mesh_count = h.instanced_mesh_count;
    memcpy(&out->bounds, h.bounds, sizeof out->bounds);
    /* Cross-references must stay inside the arrays. */
    for (uint32_t i = 0; i < out->cluster_count; i++) {
        if ((uint64_t)out->clusters[i].first_index + out->clusters[i].index_count > out->index_count) return false;
    }
    for (uint32_t i = 0; i < out->item_count; i++) {
        if (out->items[i].cluster >= out->cluster_count || out->items[i].instance >= out->instance_count) return false;
    }
    for (uint32_t i = 0; i < out->index_count; i++) {
        if (out->indices[i] >= out->vertex_count) return false;
    }
    return true;
}

static bool pack(Cook *c, uint32_t merged, uint32_t inst_meshes, KlyZoneBatch *out) {
    const void *src[S_COUNT] = { c->verts.data, c->indices.data, c->clusters.data, c->instances.data, c->guids.data,
                                 c->items.data, c->groups.data, c->draws.data, c->ranges.data };
    uint32_t counts[S_COUNT] = { c->verts.len, c->indices.len, c->clusters.len, c->instances.len, c->guids.len,
                                 c->items.len, c->groups.len, c->draws.len, c->ranges.len };
    BatchHeader h = { .magic = BATCH_MAGIC, .version = BATCH_VERSION, .merged_mesh_count = merged,
                      .instanced_mesh_count = inst_meshes };
    uint64_t off = KLY_ALIGN_UP(sizeof(BatchHeader), 16ull);
    for (int s = 0; s < S_COUNT; s++) {
        h.counts[s] = counts[s];
        h.offsets[s] = off;
        off = KLY_ALIGN_UP(off + (uint64_t)counts[s] * g_elem_size[s], 16ull);
    }
    h.total = off;
    /* Zone-space bounds: merged vertices plus transformed instanced clusters. */
    KlyAabb b = kly_aabb_empty();
    for (uint32_t i = 0; i < c->items.len; i++) {
        const KlyGpuCluster *cl = &c->clusters.data[c->items.data[i].cluster];
        const KlyGpuInstance *in = &c->instances.data[c->items.data[i].instance];
        KlyMat4 m = kly_mat4_identity();
        for (int r = 0; r < 3; r++) {
            for (int col = 0; col < 4; col++) m.m[col * 4 + r] = in->model[r][col];
        }
        KlyAabb cb = { kly_v3(cl->aabb_min[0], cl->aabb_min[1], cl->aabb_min[2]),
                       kly_v3(cl->aabb_max[0], cl->aabb_max[1], cl->aabb_max[2]) };
        KlyAabb wb = kly_aabb_transform(cb, m);
        kly_aabb_expand(&b, wb.min);
        kly_aabb_expand(&b, wb.max);
    }
    if (c->items.len == 0) b = (KlyAabb){ kly_v3(0, 0, 0), kly_v3(0, 0, 0) };
    memcpy(h.bounds, &b, sizeof h.bounds);
    uint8_t *blob = kly_alloc_aligned((size_t)off, 16);
    memset(blob, 0, (size_t)off); /* padding bytes are part of the output */
    memcpy(blob, &h, sizeof h);
    for (int s = 0; s < S_COUNT; s++) {
        if (counts[s]) memcpy(blob + h.offsets[s], src[s], (size_t)counts[s] * g_elem_size[s]);
    }
    if (!bind_views(blob, (size_t)off, out)) {
        kly_free_aligned(blob);
        return false;
    }
    out->owns_blob = true;
    return true;
}

bool kly_zone_batch_load(const void *blob, size_t size, KlyZoneBatch *out) {
    memset(out, 0, sizeof *out);
    if (!bind_views(blob, size, out)) {
        memset(out, 0, sizeof *out);
        return false;
    }
    return true;
}

void kly_zone_batch_free(KlyZoneBatch *b) {
    if (b->owns_blob) kly_free_aligned(b->blob);
    memset(b, 0, sizeof *b);
}

uint64_t kly_zone_batch_hash(const KlyZoneBatch *b) { return kly_hash_bytes(b->blob, b->blob_size, 0x6261746368ull); }

uint64_t kly_zone_batch_pick(const KlyZoneBatch *b, uint32_t instance, uint32_t vertex) {
    if (instance < b->instance_count && b->instance_guids[instance]) return b->instance_guids[instance];
    uint32_t lo = 0, hi = b->entity_range_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const KlyEntityRange *r = &b->entity_ranges[mid];
        if (vertex < r->first_vertex) hi = mid;
        else if (vertex >= r->first_vertex + r->vertex_count) lo = mid + 1;
        else return r->guid;
    }
    return 0;
}
