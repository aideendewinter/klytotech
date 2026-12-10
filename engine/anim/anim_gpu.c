/* GPU skinning and morph targets (see anim_gpu.h and shaders/skin.slang).
 * Presentation only: nothing here feeds the simulation. */
#include "anim_internal.h"

#include "kly/anim_gpu.h"
#include "kly/render.h"
#include "kly/rhi.h"

#include <math.h>

typedef struct SkinPush {
    uint32_t rest, skin, offsets, entries, weights, palette, output, prev;
    uint32_t vertex_count, mode, first, morph_count;
    uint32_t skin2;
    uint32_t centers; /* float4 per vertex (KLY_BINDLESS_NONE: none) */
} SkinPush;
_Static_assert(sizeof(SkinPush) <= KLY_PUSH_CONSTANT_SIZE, "skin push constants");

struct KlySkinInstance {
    const KlyAnimMesh *mesh;
    KlyRenderZone *zone;
    KlyRenderZoneBuffers zb;
    KlyBuffer rest, skin, skin2, offsets, entries, weights, palette, prev;
    KlyBuffer centers;         /* float4 per vertex, when the mesh has centres of rotation */
    uint32_t vertex_count, joint_count, morph_count;
    KlySkinningMode mode;
    KlyGpuCluster *clusters;   /* CPU copy: index ranges; bounds rewritten per update */
    uint32_t cluster_count;
    KlyMat4 *pal;              /* latest palette */
    float *w;                  /* latest weights */
    KlyAabb bounds;
    bool dirty, first;
    bool due;                  /* skinned by this kly_skin_gpu_execute */
    /* the mesh's contents uploaded (kly_anim_mesh_assign re-bakes it in
     * place: the parts that changed go up again with the next execute) */
    KlyAnimMeshRevision rev;
    uint64_t entries_size, weights_size; /* bytes the buffers hold */
    uint8_t stale;             /* SKIN_STALE_* */
};

enum { SKIN_STALE_REST = 1u << 0, SKIN_STALE_SKIN = 1u << 1, SKIN_STALE_MORPHS = 1u << 2 };

struct KlySkinGpu {
    KlyRenderer *r;
    KlyRhi *rhi;
    KlyPipeline pipeline;
    KlyVec(KlySkinInstance *) instances;
    KlyVec(uint8_t) scratch;
    uint64_t uploaded_bytes;   /* re-baked contents uploaded (statistics) */
};

KlySkinGpu *kly_skin_gpu_create(KlyRenderer *r) {
    KlyRhi *rhi = kly_renderer_rhi(r);
    KlyPipeline p = kly_rhi_compute_pipeline_create(rhi, &(KlyComputePipelineDesc){ kly_shader_embedded("skin.cs_skin"), "skin" });
    if (!p.id) {
        kly_log_error("anim: skinning pipeline unavailable");
        return NULL;
    }
    KlySkinGpu *g = KLY_NEW(KlySkinGpu);
    g->r = r;
    g->rhi = rhi;
    g->pipeline = p;
    return g;
}

void kly_skin_gpu_destroy(KlySkinGpu *g) {
    if (!g) return;
    while (g->instances.len) kly_skin_instance_destroy(g, g->instances.data[g->instances.len - 1]);
    kly_vec_free(&g->instances);
    kly_vec_free(&g->scratch);
    kly_rhi_pipeline_destroy(g->rhi, g->pipeline);
    kly_free(g);
}

static KlyBuffer storage(KlyRhi *rhi, const void *data, uint64_t size, const char *name) {
    KlyBuffer b = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size ? size : 16, .usage = KLY_BUFFER_STORAGE, .name = name });
    if (b.id && data && size) kly_rhi_upload_buffer_now(rhi, b, 0, data, size);
    return b;
}

/* The rest vertices as the skinning shader reads them (12 floats each). */
static float *rest_floats(const KlyAnimMesh *mesh, uint32_t vc) {
    KlyMeshData geo = kly_anim_mesh_geometry(mesh);
    float *rest = KLY_NEW_ARRAY(float, (size_t)vc * 12);
    for (uint32_t v = 0; v < vc; v++) {
        float *d = rest + (size_t)v * 12;
        memcpy(d, &geo.positions[v], 12);
        memcpy(d + 3, &geo.normals[v], 12);
        memcpy(d + 6, &geo.tangents[v], 16);
        memcpy(d + 10, &geo.uvs[v], 8);
    }
    return rest;
}

/* The centres of rotation as the shader reads them (float4 each). */
static float *center_floats(const KlyAnimMesh *mesh, uint32_t vc) {
    const KlyVec3 *c = kly_anim_mesh_centers(mesh);
    float *f = KLY_NEW_ARRAY(float, (size_t)vc * 4);
    for (uint32_t v = 0; v < vc; v++) memcpy(f + (size_t)v * 4, &c[v], 12);
    return f;
}

/* The shader's mode: 1 dual quaternion, 2 centres of rotation (a mesh
 * without centres skins linearly), 0 linear. */
static uint32_t gpu_mode(const KlySkinInstance *in) {
    if (in->mode == KLY_SKINNING_DUAL_QUATERNION) return 1u;
    if (in->mode == KLY_SKINNING_CENTER_OF_ROTATION && in->centers.id) return 2u;
    return 0u;
}

KlySkinInstance *kly_skin_instance_create(KlySkinGpu *g, const KlyAnimMesh *mesh, const KlyMaterialDesc *materials,
                                          uint32_t material_count, KlySkinningMode mode) {
    KlyMeshData geo = kly_anim_mesh_geometry(mesh);
    /* one mesh, one identity instance, drawn instanced: its vertices keep
     * the mesh's order, so the skinning output lines up with the zone */
    KlyCookMesh cm = { kly_anim_mesh_key(mesh), geo };
    KlyCookInstance ci = { 0, kly_mat4_identity(), 0 };
    KlyZoneCookDesc zd = { &cm, 1, &ci, 1, materials, material_count, 1, 0, 0 };
    KlyZoneBatch batch;
    if (!kly_zone_cook(&zd, &batch)) return NULL;
    if (batch.vertex_count != geo.vertex_count || batch.instance_count != 1) {
        kly_log_error("anim: skinned mesh %s did not cook as one instanced mesh", kly_anim_mesh_name(mesh));
        kly_zone_batch_free(&batch);
        return NULL;
    }
    KlySkinInstance *in = KLY_NEW(KlySkinInstance);
    in->mesh = mesh;
    in->mode = mode;
    in->vertex_count = geo.vertex_count;
    in->joint_count = KLY_MAX(kly_anim_mesh_joint_count(mesh), 1u);
    in->morph_count = kly_anim_mesh_morph_count(mesh);
    /* uploaded like any zone (async when the renderer is); the skinning
     * pass waits until it is resident, and views skip it until it has been
     * skinned once (hidden), so the rest pose never shows */
    in->zone = kly_renderer_zone_create(g->r, &batch, materials, material_count);
    if (!in->zone) {
        kly_zone_batch_free(&batch);
        kly_free(in);
        return NULL;
    }
    kly_renderer_zone_set_hidden(in->zone, true);
    in->zb = kly_renderer_zone_buffers(in->zone);
    in->cluster_count = batch.cluster_count;
    in->clusters = KLY_NEW_ARRAY(KlyGpuCluster, batch.cluster_count ? batch.cluster_count : 1);
    memcpy(in->clusters, batch.clusters, sizeof(KlyGpuCluster) * batch.cluster_count);
    kly_zone_batch_free(&batch);

    float *rest = rest_floats(mesh, in->vertex_count);
    in->rest = storage(g->rhi, rest, sizeof(float) * 12 * in->vertex_count, "skin rest");
    kly_free(rest);
    const KlyVertexSkin *sk = kly_anim_mesh_skin(mesh);
    if (sk) in->skin = storage(g->rhi, sk, sizeof(KlyVertexSkin) * in->vertex_count, "skin weights");
    const KlyVertexSkin *sk2 = kly_anim_mesh_skin2(mesh);
    if (sk2) in->skin2 = storage(g->rhi, sk2, sizeof(KlyVertexSkin) * in->vertex_count, "skin weights 5-8");
    if (kly_anim_mesh_centers(mesh)) {
        float *cf = center_floats(mesh, in->vertex_count);
        in->centers = storage(g->rhi, cf, sizeof(float) * 4 * in->vertex_count, "skin centres of rotation");
        kly_free(cf);
    }
    const uint32_t *off = kly_anim_mesh_morph_offsets(mesh);
    in->offsets = storage(g->rhi, off, sizeof(uint32_t) * (in->vertex_count + 1), "skin morph offsets");
    in->entries_size = sizeof(KlyMorphEntry) * off[in->vertex_count];
    in->entries = storage(g->rhi, kly_anim_mesh_morph_entries(mesh), in->entries_size, "skin morph entries");
    in->weights_size = sizeof(float) * (in->morph_count ? in->morph_count : 1);
    in->weights = storage(g->rhi, NULL, in->weights_size, "skin morph weights");
    in->rev = kly_anim_mesh_revision(mesh);
    in->palette = storage(g->rhi, NULL, sizeof(KlyMat4) * in->joint_count, "skin palette");
    /* the renderer's motion-vector hook: float4 per vertex, read by the velocity pass */
    in->prev = kly_renderer_zone_prev_positions(in->zone);
    in->pal = KLY_NEW_ARRAY(KlyMat4, in->joint_count);
    for (uint32_t j = 0; j < in->joint_count; j++) in->pal[j] = kly_mat4_identity();
    in->w = KLY_NEW_ARRAY(float, in->morph_count ? in->morph_count : 1);
    for (uint32_t t = 0; t < in->morph_count; t++) in->w[t] = kly_anim_mesh_morph(mesh, t)->default_weight;
    in->bounds = kly_anim_mesh_rest_bounds(mesh);
    in->first = true;
    in->dirty = true;
    kly_vec_push(&g->instances, in);
    return in;
}

void kly_skin_instance_destroy(KlySkinGpu *g, KlySkinInstance *in) {
    if (!in) return;
    for (uint32_t i = 0; i < g->instances.len; i++)
        if (g->instances.data[i] == in) {
            kly_vec_remove_at(&g->instances, i);
            break;
        }
    KlyBuffer bufs[] = { in->rest, in->skin, in->skin2, in->offsets, in->entries, in->weights, in->palette, in->centers }; /* prev: the zone's */
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); i++)
        if (bufs[i].id) kly_rhi_buffer_destroy(g->rhi, bufs[i]);
    kly_renderer_zone_destroy(g->r, in->zone);
    kly_free(in->clusters);
    kly_free(in->pal);
    kly_free(in->w);
    kly_free(in);
}

/* The mesh was re-baked in place since its last upload: what to upload
 * again (the next execute), and the weights resized to its targets. */
static void notice_rebake(KlySkinInstance *in) {
    KlyAnimMeshRevision r = kly_anim_mesh_revision(in->mesh);
    if (r.all == in->rev.all) return;
    if (r.rest != in->rev.rest) in->stale |= SKIN_STALE_REST;
    if (r.skin != in->rev.skin) in->stale |= SKIN_STALE_SKIN;
    if (r.morphs != in->rev.morphs) in->stale |= SKIN_STALE_MORPHS;
    in->rev = r;
    uint32_t mc = kly_anim_mesh_morph_count(in->mesh);
    if (mc != in->morph_count) {
        in->morph_count = mc;
        in->w = (float *)kly_realloc(in->w, sizeof(float) * (mc ? mc : 1));
        for (uint32_t t = 0; t < mc; t++) in->w[t] = kly_anim_mesh_morph(in->mesh, t)->default_weight;
    }
    in->dirty = true;
}

void kly_skin_instance_update(KlySkinInstance *in, const KlyMat4 *palette, const float *weights) {
    notice_rebake(in);
    if (palette) memcpy(in->pal, palette, sizeof(KlyMat4) * in->joint_count);
    kly_anim_mesh_resolve_weights(in->mesh, weights, in->w); /* clamped; driven (corrective) targets from their drivers */
    in->bounds = kly_anim_deformed_bounds(in->mesh, in->w, in->pal);
    /* the GPU rounds differently from the CPU at the extremes */
    float slack = 1e-4f * kly_v3_len(kly_v3_sub(in->bounds.max, in->bounds.min)) + 1e-5f;
    in->bounds.min = kly_v3_sub(in->bounds.min, kly_v3(slack, slack, slack));
    in->bounds.max = kly_v3_add(in->bounds.max, kly_v3(slack, slack, slack));
    if (in->mode == KLY_SKINNING_DUAL_QUATERNION) {
        /* dual quaternions move a vertex along an arc between its joints'
         * placements, not their convex hull: an arc of up to 180 degrees
         * strays at most half its chord, itself within the hull's diagonal */
        float half = 0.5f * kly_v3_len(kly_v3_sub(in->bounds.max, in->bounds.min));
        KlyVec3 pad = kly_v3(half, half, half);
        in->bounds.min = kly_v3_sub(in->bounds.min, pad);
        in->bounds.max = kly_v3_add(in->bounds.max, pad);
    }
    in->dirty = true;
}

void kly_skin_instance_set_mode(KlySkinInstance *in, KlySkinningMode mode) {
    in->mode = mode;
    in->dirty = true;
}

KlyRenderZone *kly_skin_instance_zone(const KlySkinInstance *in) { return in->zone; }
KlyBuffer kly_skin_instance_vertices(const KlySkinInstance *in) { return in->zb.vertices; }
KlyBuffer kly_skin_instance_prev_positions(const KlySkinInstance *in) { return in->prev; }
uint32_t kly_skin_instance_vertex_count(const KlySkinInstance *in) { return in->vertex_count; }
KlyAabb kly_skin_instance_bounds(const KlySkinInstance *in) { return in->bounds; }
uint64_t kly_skin_gpu_rebake_bytes(const KlySkinGpu *g) { return g ? g->uploaded_bytes : 0; }

/* Every cluster gets the whole deformed bounds and no back-face cone. */
static void cluster_bounds(KlySkinInstance *in) {
    KlyAabb b = in->bounds;
    KlyVec3 c = kly_aabb_center(b);
    float r = kly_v3_len(kly_v3_sub(b.max, c));
    for (uint32_t i = 0; i < in->cluster_count; i++) {
        KlyGpuCluster *cl = &in->clusters[i];
        cl->center[0] = c.x, cl->center[1] = c.y, cl->center[2] = c.z, cl->radius = r;
        cl->aabb_min[0] = b.min.x, cl->aabb_min[1] = b.min.y, cl->aabb_min[2] = b.min.z;
        cl->aabb_max[0] = b.max.x, cl->aabb_max[1] = b.max.y, cl->aabb_max[2] = b.max.z;
        cl->cone_axis[0] = 0, cl->cone_axis[1] = 0, cl->cone_axis[2] = 1, cl->cone_cutoff = 1.0f;
    }
}

#define READS (KLY_RHI_ACCESS_SHADER_READ | KLY_RHI_ACCESS_COMPUTE_READ)

/* Instances skinned this time: changed and their zone on the GPU (an
 * async upload still copying would race the skinning writes). */
static bool skin_due(const KlySkinInstance *in) { return in->dirty && kly_renderer_zone_resident(in->zone); }

/* A buffer of at least `size` bytes for re-baked contents: the same one
 * when it fits, else a new one (the old one is destroyed once the GPU is
 * done with it). */
static void fit_buffer(KlySkinGpu *g, KlyBuffer *b, uint64_t *have, uint64_t size, const char *name) {
    if (size <= *have && b->id) return;
    if (b->id) kly_rhi_buffer_destroy(g->rhi, *b);
    *have = size ? size : 16;
    *b = kly_rhi_buffer_create(g->rhi, &(KlyBufferDesc){ .size = *have, .usage = KLY_BUFFER_STORAGE, .name = name });
}

uint32_t kly_skin_gpu_execute(KlySkinGpu *g) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        /* (kly_skin_instance_update noticed a re-bake: an instance not
         * updated since may outlive its mesh until its owner drops it) */
        in->due = skin_due(in);
        n += in->due;
    }
    if (!n) return 0;
    KlyCmd *cmd = kly_rhi_cmd_begin(g->rhi, KLY_QUEUE_GRAPHICS);
    kly_cmd_begin_label(cmd, "skinning");
    KlyVec(KlyBarrier) bar = { 0 };
    /* 0. re-baked meshes: the parts that changed (buffers that must grow are
     * new ones); the rest stays on the GPU */
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        if (!in->due || !in->stale) continue;
        if (in->stale & SKIN_STALE_MORPHS) {
            const uint32_t *off = kly_anim_mesh_morph_offsets(in->mesh);
            uint64_t es = sizeof(KlyMorphEntry) * off[in->vertex_count];
            fit_buffer(g, &in->entries, &in->entries_size, es, "skin morph entries");
            fit_buffer(g, &in->weights, &in->weights_size, sizeof(float) * (in->morph_count ? in->morph_count : 1), "skin morph weights");
            kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->offsets, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
            kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->entries, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
        }
        if (in->stale & SKIN_STALE_REST) kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->rest, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
        if ((in->stale & SKIN_STALE_SKIN) && in->skin.id)
            kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->skin, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
        if ((in->stale & SKIN_STALE_SKIN) && in->skin2.id)
            kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->skin2, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
        if ((in->stale & SKIN_STALE_SKIN) && in->centers.id)
            kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->centers, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
    }
    if (bar.len) {
        kly_cmd_barriers(cmd, bar.data, bar.len);
        kly_vec_clear(&bar);
        for (uint32_t i = 0; i < g->instances.len; i++) {
            KlySkinInstance *in = g->instances.data[i];
            if (!in->due || !in->stale) continue;
            const KlyAnimMesh *mesh = in->mesh;
            if (in->stale & SKIN_STALE_REST) {
                float *rest = rest_floats(mesh, in->vertex_count);
                kly_cmd_upload_buffer(cmd, in->rest, 0, rest, sizeof(float) * 12 * in->vertex_count);
                kly_free(rest);
                kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->rest, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
            }
            if (in->stale & SKIN_STALE_SKIN) {
                if (in->skin.id) kly_cmd_upload_buffer(cmd, in->skin, 0, kly_anim_mesh_skin(mesh), sizeof(KlyVertexSkin) * in->vertex_count);
                if (in->skin2.id) kly_cmd_upload_buffer(cmd, in->skin2, 0, kly_anim_mesh_skin2(mesh), sizeof(KlyVertexSkin) * in->vertex_count);
                if (in->skin.id) kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->skin, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
                if (in->skin2.id) kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->skin2, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
                if (in->centers.id) {
                    float *cf = center_floats(mesh, in->vertex_count);
                    kly_cmd_upload_buffer(cmd, in->centers, 0, cf, sizeof(float) * 4 * in->vertex_count);
                    kly_free(cf);
                    kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->centers, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
                    g->uploaded_bytes += sizeof(float) * 4 * in->vertex_count;
                }
            }
            if (in->stale & SKIN_STALE_MORPHS) {
                const uint32_t *off = kly_anim_mesh_morph_offsets(mesh);
                kly_cmd_upload_buffer(cmd, in->offsets, 0, off, sizeof(uint32_t) * (in->vertex_count + 1));
                if (off[in->vertex_count])
                    kly_cmd_upload_buffer(cmd, in->entries, 0, kly_anim_mesh_morph_entries(mesh), sizeof(KlyMorphEntry) * off[in->vertex_count]);
                kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->offsets, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
                kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->entries, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
            }
            g->uploaded_bytes += (in->stale & SKIN_STALE_REST ? sizeof(float) * 12 * in->vertex_count : 0) +
                                 (in->stale & SKIN_STALE_SKIN ? sizeof(KlyVertexSkin) * in->vertex_count * (in->skin2.id ? 2 : 1) : 0) +
                                 (in->stale & SKIN_STALE_MORPHS ? sizeof(uint32_t) * (in->vertex_count + 1) +
                                                                      sizeof(KlyMorphEntry) * kly_anim_mesh_morph_offsets(mesh)[in->vertex_count]
                                                                : 0);
            in->stale = 0;
        }
        kly_cmd_barriers(cmd, bar.data, bar.len);
        kly_vec_clear(&bar);
    }
    /* 1. uploads: palette, weights, cluster bounds */
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        if (!in->due) continue;
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->palette, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->weights, READS, KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->zb.clusters, READS | (in->first ? KLY_RHI_ACCESS_TRANSFER_WRITE : 0u),
                                          KLY_RHI_ACCESS_TRANSFER_WRITE, true }));
    }
    kly_cmd_barriers(cmd, bar.data, bar.len);
    kly_vec_clear(&bar);
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        if (!in->due) continue;
        uint32_t gm = gpu_mode(in);
        if (gm == 2) {
            /* rows of the affine 3x4, then the rotation quaternion: 64 B
             * per joint (skin.slang; the scale is the rows' column lengths) */
            float *cr = (float *)kly_alloc(sizeof(float) * 16 * in->joint_count);
            for (uint32_t j = 0; j < in->joint_count; j++) {
                const float *mm = in->pal[j].m;
                float *o = cr + 16 * j;
                for (int r = 0; r < 3; r++) o[4 * r] = mm[r], o[4 * r + 1] = mm[4 + r], o[4 * r + 2] = mm[8 + r], o[4 * r + 3] = mm[12 + r];
                KlyQuat q = kly_dual_quat_from_mat4(in->pal[j]).real;
                o[12] = q.x, o[13] = q.y, o[14] = q.z, o[15] = q.w;
            }
            kly_cmd_upload_buffer(cmd, in->palette, 0, cr, sizeof(float) * 16 * in->joint_count);
            kly_free(cr);
        } else if (gm == 1) {
            /* real, dual, (scale, 0, 0, 0): 48 B per joint (skin.slang) */
            float *dq = (float *)kly_alloc(sizeof(float) * 12 * in->joint_count);
            for (uint32_t j = 0; j < in->joint_count; j++) {
                KlyDualQuat d = kly_dual_quat_from_mat4(in->pal[j]);
                float *o = dq + 12 * j;
                o[0] = d.real.x, o[1] = d.real.y, o[2] = d.real.z, o[3] = d.real.w;
                o[4] = d.dual.x, o[5] = d.dual.y, o[6] = d.dual.z, o[7] = d.dual.w;
                o[8] = kly_mat4_uniform_scale(in->pal[j]), o[9] = o[10] = o[11] = 0.0f;
            }
            kly_cmd_upload_buffer(cmd, in->palette, 0, dq, sizeof(float) * 12 * in->joint_count);
            kly_free(dq);
        } else {
            kly_cmd_upload_buffer(cmd, in->palette, 0, in->pal, sizeof(KlyMat4) * in->joint_count);
        }
        if (in->morph_count) kly_cmd_upload_buffer(cmd, in->weights, 0, in->w, sizeof(float) * in->morph_count);
        cluster_bounds(in);
        if (in->cluster_count)
            kly_cmd_upload_buffer(cmd, in->zb.clusters, 0, in->clusters, sizeof(KlyGpuCluster) * in->cluster_count);
        kly_renderer_zone_set_bounds(in->zone, in->bounds);
    }
    /* 2. skinning */
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        if (!in->due) continue;
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->palette, KLY_RHI_ACCESS_TRANSFER_WRITE, KLY_RHI_ACCESS_COMPUTE_READ, false }));
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->weights, KLY_RHI_ACCESS_TRANSFER_WRITE, KLY_RHI_ACCESS_COMPUTE_READ, false }));
        /* (the first time also after the zone's upload copy) */
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->zb.vertices, READS | (in->first ? KLY_RHI_ACCESS_TRANSFER_WRITE : 0u),
                                          KLY_RHI_ACCESS_COMPUTE_READ | KLY_RHI_ACCESS_COMPUTE_WRITE, false }));
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->prev, READS, KLY_RHI_ACCESS_COMPUTE_WRITE, true }));
    }
    kly_cmd_barriers(cmd, bar.data, bar.len);
    kly_vec_clear(&bar);
    kly_cmd_bind_pipeline(cmd, g->pipeline);
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        if (!in->due) continue;
        SkinPush pc = {
            .rest = kly_rhi_buffer_bindless(g->rhi, in->rest),
            .skin = in->skin.id ? kly_rhi_buffer_bindless(g->rhi, in->skin) : KLY_BINDLESS_NONE,
            .skin2 = in->skin2.id ? kly_rhi_buffer_bindless(g->rhi, in->skin2) : KLY_BINDLESS_NONE,
            .offsets = kly_rhi_buffer_bindless(g->rhi, in->offsets),
            .entries = kly_rhi_buffer_bindless(g->rhi, in->entries),
            .weights = kly_rhi_buffer_bindless(g->rhi, in->weights),
            .palette = kly_rhi_buffer_bindless(g->rhi, in->palette),
            .output = kly_rhi_buffer_bindless(g->rhi, in->zb.vertices),
            .prev = kly_rhi_buffer_bindless(g->rhi, in->prev),
            .vertex_count = in->vertex_count,
            .mode = gpu_mode(in),
            .centers = in->centers.id ? kly_rhi_buffer_bindless(g->rhi, in->centers) : KLY_BINDLESS_NONE,
            .first = in->first ? 1u : 0u,
            .morph_count = in->morph_count,
        };
        kly_cmd_push_constants(cmd, &pc, sizeof pc, 0);
        kly_cmd_dispatch(cmd, (in->vertex_count + 63) / 64, 1, 1);
        if (in->first) kly_renderer_zone_set_hidden(in->zone, false); /* skinned: views may draw it */
        in->first = false;
        in->dirty = false;
        in->due = false;
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->zb.vertices, KLY_RHI_ACCESS_COMPUTE_WRITE, READS, false }));
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->prev, KLY_RHI_ACCESS_COMPUTE_WRITE, READS, false }));
        kly_vec_push(&bar, ((KlyBarrier){ { 0 }, in->zb.clusters, KLY_RHI_ACCESS_TRANSFER_WRITE, READS, false }));
    }
    /* 3. readable by culling and the mesh passes submitted after this */
    kly_cmd_barriers(cmd, bar.data, bar.len);
    kly_vec_free(&bar);
    kly_cmd_end_label(cmd);
    kly_rhi_submit(g->rhi, &(KlySubmitDesc){ &cmd, 1, NULL, 0, NULL });
    return n;
}
