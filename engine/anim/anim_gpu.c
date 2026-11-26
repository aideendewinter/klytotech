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
} SkinPush;
_Static_assert(sizeof(SkinPush) <= KLY_PUSH_CONSTANT_SIZE, "skin push constants");

struct KlySkinInstance {
    const KlyAnimMesh *mesh;
    KlyRenderZone *zone;
    KlyRenderZoneBuffers zb;
    KlyBuffer rest, skin, skin2, offsets, entries, weights, palette, prev;
    uint32_t vertex_count, joint_count, morph_count;
    KlySkinningMode mode;
    KlyGpuCluster *clusters;   /* CPU copy: index ranges; bounds rewritten per update */
    uint32_t cluster_count;
    KlyMat4 *pal;              /* latest palette */
    float *w;                  /* latest weights */
    KlyAabb bounds;
    bool dirty, first;
    bool due;                  /* skinned by this kly_skin_gpu_execute */
};

struct KlySkinGpu {
    KlyRenderer *r;
    KlyRhi *rhi;
    KlyPipeline pipeline;
    KlyVec(KlySkinInstance *) instances;
    KlyVec(uint8_t) scratch;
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

    float *rest = KLY_NEW_ARRAY(float, (size_t)in->vertex_count * 12);
    for (uint32_t v = 0; v < in->vertex_count; v++) {
        float *d = rest + (size_t)v * 12;
        memcpy(d, &geo.positions[v], 12);
        memcpy(d + 3, &geo.normals[v], 12);
        memcpy(d + 6, &geo.tangents[v], 16);
        memcpy(d + 10, &geo.uvs[v], 8);
    }
    in->rest = storage(g->rhi, rest, sizeof(float) * 12 * in->vertex_count, "skin rest");
    kly_free(rest);
    const KlyVertexSkin *sk = kly_anim_mesh_skin(mesh);
    if (sk) in->skin = storage(g->rhi, sk, sizeof(KlyVertexSkin) * in->vertex_count, "skin weights");
    const KlyVertexSkin *sk2 = kly_anim_mesh_skin2(mesh);
    if (sk2) in->skin2 = storage(g->rhi, sk2, sizeof(KlyVertexSkin) * in->vertex_count, "skin weights 5-8");
    const uint32_t *off = kly_anim_mesh_morph_offsets(mesh);
    in->offsets = storage(g->rhi, off, sizeof(uint32_t) * (in->vertex_count + 1), "skin morph offsets");
    in->entries = storage(g->rhi, kly_anim_mesh_morph_entries(mesh), sizeof(KlyMorphEntry) * off[in->vertex_count],
                          "skin morph entries");
    in->weights = storage(g->rhi, NULL, sizeof(float) * (in->morph_count ? in->morph_count : 1), "skin morph weights");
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
    KlyBuffer bufs[] = { in->rest, in->skin, in->skin2, in->offsets, in->entries, in->weights, in->palette }; /* prev: the zone's */
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bufs); i++)
        if (bufs[i].id) kly_rhi_buffer_destroy(g->rhi, bufs[i]);
    kly_renderer_zone_destroy(g->r, in->zone);
    kly_free(in->clusters);
    kly_free(in->pal);
    kly_free(in->w);
    kly_free(in);
}

void kly_skin_instance_update(KlySkinInstance *in, const KlyMat4 *palette, const float *weights) {
    if (palette) memcpy(in->pal, palette, sizeof(KlyMat4) * in->joint_count);
    for (uint32_t t = 0; t < in->morph_count; t++) {
        const KlyMorphTarget *mt = kly_anim_mesh_morph(in->mesh, t);
        float w = weights ? weights[t] : mt->default_weight;
        in->w[t] = w < mt->slider_min ? mt->slider_min : w > mt->slider_max ? mt->slider_max : w;
    }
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

uint32_t kly_skin_gpu_execute(KlySkinGpu *g) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < g->instances.len; i++) {
        KlySkinInstance *in = g->instances.data[i];
        in->due = skin_due(in);
        n += in->due;
    }
    if (!n) return 0;
    KlyCmd *cmd = kly_rhi_cmd_begin(g->rhi, KLY_QUEUE_GRAPHICS);
    kly_cmd_begin_label(cmd, "skinning");
    KlyVec(KlyBarrier) bar = { 0 };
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
        if (in->mode == KLY_SKINNING_DUAL_QUATERNION) {
            KlyDualQuat *dq = (KlyDualQuat *)kly_alloc(sizeof(KlyDualQuat) * in->joint_count);
            for (uint32_t j = 0; j < in->joint_count; j++) dq[j] = kly_dual_quat_from_mat4(in->pal[j]);
            kly_cmd_upload_buffer(cmd, in->palette, 0, dq, sizeof(KlyDualQuat) * in->joint_count);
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
            .mode = in->mode == KLY_SKINNING_DUAL_QUATERNION ? 1u : 0u,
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
