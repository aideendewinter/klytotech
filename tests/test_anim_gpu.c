/* GPU skinning and morphs: compute output compared with the CPU reference
 * (positions, no pixels), previous positions, culling bounds, and a frame
 * drawing the skinned zone, under validation (incl. synchronization).
 * Skips cleanly without a Vulkan device. */
#include "kly_test.h"
#include "kly/anim.h"
#include "kly/anim_gpu.h"
#include "kly/render.h"

#include <math.h>
#include <stdio.h>

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_anim_gpu", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "skinning tests on a Vulkan device" : "no Vulkan device, GPU tests skipped");
        noted = true;
    }
    return rhi;
}

static void gpu_done(KlyRhi *rhi) {
    kly_rhi_wait_idle(rhi);
    uint32_t live[4];
    kly_rhi_live_counts(rhi, live);
    KLY_EXPECT_EQ_INT(live[0] + live[1] + live[2] + live[3], 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_rhi_destroy(rhi);
}

/* A tube of rings along +Y (y = 0..2), skinned to two joints with a soft
 * middle, plus two morph targets. */
typedef struct Tube {
    KlyVec3 pos[9 * 8];
    uint32_t idx[8 * 8 * 6];
    KlyVertexSkin skin[9 * 8], skin2[9 * 8];
    uint32_t vc, ic;
} Tube;

static KlyAnimMesh *tube_mesh_ex(Tube *t, bool eight);
static KlyAnimMesh *tube_mesh(Tube *t) { return tube_mesh_ex(t, false); }

/* eight: the same weights split over both streams, in other orders */
static KlyAnimMesh *tube_mesh_ex(Tube *t, bool eight) {
    memset(t, 0, sizeof *t);
    for (uint32_t r = 0; r < 9; r++)
        for (uint32_t s = 0; s < 8; s++) {
            float a = (float)s / 8.0f * 6.2831853f;
            uint32_t v = r * 8 + s;
            t->pos[v] = kly_v3(0.2f * cosf(a), (float)r * 0.25f, 0.2f * sinf(a));
            float w1 = r <= 3 ? 0.0f : r >= 5 ? 1.0f : (float)(r - 3) / 2.0f;
            t->skin[v] = (KlyVertexSkin){ { 0, 1, 0, 0 }, { 1.0f - w1, w1, 0, 0 } };
            if (eight) {
                t->skin[v] = (KlyVertexSkin){ { 0, 1, 0, 0 }, { 0.5f * (1.0f - w1), 0.25f * w1, 0, 0 } };
                t->skin2[v] = (KlyVertexSkin){ { 1, 0, 1, 0 }, { 0.5f * w1, 0.5f * (1.0f - w1), 0.25f * w1, 0 } };
            }
        }
    t->vc = 72;
    for (uint32_t r = 0; r < 8; r++)
        for (uint32_t s = 0; s < 8; s++) {
            uint32_t a = r * 8 + s, b = r * 8 + (s + 1) % 8, c = a + 8, d = b + 8;
            uint32_t q[6] = { a, c, b, b, c, d };
            for (int k = 0; k < 6; k++) t->idx[t->ic++] = q[k];
        }
    static const char *joints[2] = { "base", "tip" };
    static uint32_t top_idx[8];
    static KlyVec3 top_d[8];
    for (uint32_t s = 0; s < 8; s++) top_idx[s] = 64 + s, top_d[s] = kly_v3(0, 0.3f, 0);
    static KlyVec3 bulge[72];
    for (uint32_t v = 0; v < 72; v++) bulge[v] = kly_v3(t->pos[v].x * 0.5f, 0, t->pos[v].z * 0.5f);
    KlyMorphTargetDesc morphs[2] = { { "stretch", 8, top_idx, top_d, NULL, NULL, 0, 0, -1, 0 },
                                     { "bulge", 0, NULL, bulge, NULL, NULL, 0, 0, -1, 0 } };
    KlyAnimMeshDesc d = { 0 };
    d.name = "tube";
    d.id = 42;
    d.geometry = (KlyMeshData){ .positions = t->pos, .normals = NULL, .uvs = NULL, .tangents = NULL, .vertex_count = t->vc, .indices = t->idx, .index_count = t->ic, .submeshes = NULL, .submesh_count = 0 };
    d.skin = t->skin;
    d.skin2 = eight ? t->skin2 : NULL;
    d.joints = (KlySkinDesc){ 2, joints, NULL };
    d.morphs = morphs;
    d.morph_count = 2;
    return kly_anim_mesh_create(&d);
}

static void palette_for(float angle, KlyMat4 *pal) {
    /* base at the origin, tip at y = 1 bending about Z; inverse binds are
     * the rest models' inverses */
    KlyMat4 base = kly_mat4_identity();
    KlyMat4 tip = kly_mat4_mul(kly_mat4_translate(kly_v3(0, 1, 0)), kly_mat4_from_quat(kly_quat_axis_angle(kly_v3(0, 0, 1), angle)));
    KlyMat4 obj = kly_mat4_translate(kly_v3(3, 0, -5)); /* zone space */
    pal[0] = kly_mat4_mul(obj, base);
    pal[1] = kly_mat4_mul(obj, kly_mat4_mul(tip, kly_mat4_inverse(kly_mat4_translate(kly_v3(0, 1, 0)))));
}

static void readback(KlyRhi *rhi, KlyBuffer src, uint64_t size, void *out) { KLY_EXPECT(kly_rhi_readback_buffer_now(rhi, src, 0, out, size)); }

KLY_TEST(anim_gpu_skinning_matches_cpu) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlySkinGpu *sg = kly_skin_gpu_create(r);
    KLY_REQUIRE(sg);
    Tube tube;
    KlyAnimMesh *mesh = tube_mesh(&tube);
    KlyMaterialDesc mat = { .base_color = { 0.8f, 0.4f, 0.2f, 1 }, .roughness = 0.6f, .base_color_texture = KLY_BINDLESS_NONE };
    KlySkinInstance *inst = kly_skin_instance_create(sg, mesh, &mat, 1, KLY_SKINNING_LINEAR);
    KLY_REQUIRE(inst);
    KLY_EXPECT_EQ_INT(kly_skin_instance_vertex_count(inst), 72);
    KlyGpuVertex *gv = KLY_NEW_ARRAY(KlyGpuVertex, 72);
    KlyVec3 cpu[72], first[72];
    KlyVec4 prev[72];
    for (int mode = 0; mode < 2; mode++) {
        kly_skin_instance_set_mode(inst, mode ? KLY_SKINNING_DUAL_QUATERNION : KLY_SKINNING_LINEAR);
        for (int frame = 0; frame < 3; frame++) {
            KlyMat4 pal[2];
            palette_for(0.4f * (float)(frame + 1), pal);
            float w[2] = { 0.25f * (float)frame, frame == 2 ? 0.5f : 0.0f };
            kly_skin_instance_update(inst, pal, w);
            kly_rhi_frame_begin(rhi);
            KLY_EXPECT_EQ_INT(kly_skin_gpu_execute(sg), 1);
            KLY_EXPECT_EQ_INT(kly_skin_gpu_execute(sg), 0); /* nothing new */
            kly_rhi_frame_end(rhi);
            kly_rhi_wait_idle(rhi);
            readback(rhi, kly_skin_instance_vertices(inst), sizeof(KlyGpuVertex) * 72, gv);
            readback(rhi, kly_skin_instance_prev_positions(inst), sizeof(KlyVec4) * 72, prev);
            kly_anim_deform(mesh, w, pal, mode ? KLY_SKINNING_DUAL_QUATERNION : KLY_SKINNING_LINEAR,
                            &(KlyDeformOut){ cpu, NULL, NULL });
            KlyAabb bb = kly_skin_instance_bounds(inst);
            for (uint32_t v = 0; v < 72; v++) {
                KlyVec3 g = kly_v3(gv[v].px, gv[v].py, gv[v].pz);
                KLY_EXPECT(kly_v3_near(g, cpu[v], 2e-5f));
                KlyAabb pt = { g, g };
                KLY_EXPECT(kly_aabb_contains(bb, pt));
                /* previous positions: last frame's output (the first frame: itself) */
                if (mode == 0 && frame == 0) {
                    KLY_EXPECT(kly_v3_near(kly_v3(prev[v].x, prev[v].y, prev[v].z), g, 1e-6f));
                    first[v] = g;
                } else if (mode == 0 && frame == 1) {
                    KLY_EXPECT(kly_v3_near(kly_v3(prev[v].x, prev[v].y, prev[v].z), first[v], 1e-6f));
                }
            }
        }
    }
    KLY_EXPECT(kly_aabb_contains(kly_renderer_zone_bounds(kly_skin_instance_zone(inst)), kly_skin_instance_bounds(inst)));
    kly_free(gv);
    kly_skin_instance_destroy(sg, inst);
    kly_skin_gpu_destroy(sg);
    kly_anim_mesh_destroy(mesh);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* A re-bake in place (kly_anim_mesh_assign): the same topology with moved
 * vertices, other skin weights and another morph set keeps the mesh's
 * address and its GPU instance, which uploads what changed and skins like
 * the CPU reference of the new contents; another topology is refused. And
 * sparse targets in ascending order take the fast path, giving the bytes
 * the dense path gives (the same targets listed in descending order). */
static KlyAnimMesh *tube_rebaked(const Tube *t0, float grow, bool three, bool descending) {
    static Tube t;
    t = *t0;
    for (uint32_t v = 0; v < t.vc; v++) {
        t.pos[v] = kly_v3(t.pos[v].x * grow, t.pos[v].y, t.pos[v].z * grow);
        float w1 = t.skin[v].weights[1];
        if (w1 > 0 && w1 < 1) t.skin[v].weights[1] = w1 * 0.9f, t.skin[v].weights[0] = 1.0f - w1 * 0.9f;
    }
    static const char *joints[2] = { "base", "tip" };
    static uint32_t top_idx[8], mid_idx[16];
    static KlyVec3 top_d[8], mid_d[16], mid_n[16];
    for (uint32_t s = 0; s < 8; s++) {
        uint32_t k = descending ? 7 - s : s;
        top_idx[k] = 64 + s, top_d[k] = kly_v3(0, 0.3f * grow, 0);
    }
    for (uint32_t s = 0; s < 16; s++) {
        uint32_t k = descending ? 15 - s : s;
        mid_idx[k] = 24 + s, mid_d[k] = s == 3 ? kly_v3(0, 0, 0) : kly_v3(0.01f * (float)s, 0, 0); /* one zero delta: dropped */
        mid_n[k] = kly_v3(0, 0.001f * (float)s, 0);
    }
    static KlyVec3 bulge[72];
    for (uint32_t v = 0; v < 72; v++) bulge[v] = kly_v3(t.pos[v].x * 0.5f, 0, t.pos[v].z * 0.5f);
    KlyMorphTargetDesc morphs[3] = { { "stretch", 8, top_idx, top_d, NULL, NULL, 0, 0, -1, 0 },
                                     { "bulge", 0, NULL, bulge, NULL, NULL, 0, 0, -1, 0 },
                                     { "middle", 16, mid_idx, mid_d, mid_n, NULL, 0, 0, -1, 0 } };
    KlyAnimMeshDesc d = { 0 };
    d.name = "tube";
    d.id = 42;
    d.geometry = (KlyMeshData){ .positions = t.pos, .vertex_count = t.vc, .indices = t.idx, .index_count = t.ic };
    d.skin = t.skin;
    d.joints = (KlySkinDesc){ 2, joints, NULL };
    d.morphs = morphs;
    d.morph_count = three ? 3 : 2;
    return kly_anim_mesh_create(&d);
}

KLY_TEST(anim_gpu_rebake_in_place) {
    Tube tube;
    KlyAnimMesh *mesh = tube_mesh(&tube);
    /* the fast path's bytes */
    KlyAnimMesh *a = tube_rebaked(&tube, 1.1f, true, false), *b = tube_rebaked(&tube, 1.1f, true, true);
    KLY_EXPECT_EQ_U64(kly_anim_mesh_hash(a), kly_anim_mesh_hash(b));
    KLY_EXPECT_EQ_INT(kly_anim_mesh_morph(a, 2)->count, 15);
    kly_anim_mesh_destroy(b);
    /* another topology is refused (src stays the caller's) */
    Tube other = tube;
    other.ic -= 6;
    KlyAnimMeshDesc od = { .name = "tube", .id = 42, .geometry = { .positions = other.pos, .vertex_count = other.vc, .indices = other.idx,
                                                                  .index_count = other.ic } };
    KlyAnimMesh *o = kly_anim_mesh_create(&od);
    KLY_EXPECT(kly_anim_mesh_assign(mesh, o) == UINT32_MAX);
    kly_anim_mesh_destroy(o);
    KlyRhi *rhi = gpu();
    KlyRenderer *r = rhi ? kly_renderer_create(rhi, NULL) : NULL;
    KlySkinGpu *sg = r ? kly_skin_gpu_create(r) : NULL;
    KlyMaterialDesc mat = { .base_color = { 0.8f, 0.4f, 0.2f, 1 }, .roughness = 0.6f, .base_color_texture = KLY_BINDLESS_NONE };
    KlySkinInstance *inst = sg ? kly_skin_instance_create(sg, mesh, &mat, 1, KLY_SKINNING_LINEAR) : NULL;
    KlyGpuVertex gv[72];
    KlyVec3 cpu[72];
    for (int step = 0; step < 3; ++step) {
        if (step) {
            /* re-baked: moved, re-weighted, a third target (then only the morphs) */
            KlyAnimMeshRevision r0 = kly_anim_mesh_revision(mesh);
            KlyAnimMesh *nb = step == 1 ? a : tube_rebaked(&tube, 1.1f, true, false);
            if (step == 2) {
                /* the same contents: nothing changed */
                KLY_EXPECT_EQ_INT(kly_anim_mesh_assign(mesh, nb), 0);
                nb = tube_rebaked(&tube, 1.1f, false, false);
            }
            uint32_t ch = kly_anim_mesh_assign(mesh, nb);
            KlyAnimMeshRevision r1 = kly_anim_mesh_revision(mesh);
            KLY_EXPECT(r1.serial == r0.serial && r1.all == r0.all + 1);
            if (step == 1) KLY_EXPECT_EQ_INT(ch, KLY_ANIM_MESH_CHANGED_REST | KLY_ANIM_MESH_CHANGED_SKIN | KLY_ANIM_MESH_CHANGED_MORPHS);
            else KLY_EXPECT_EQ_INT(ch, KLY_ANIM_MESH_CHANGED_MORPHS);
            KLY_EXPECT_EQ_INT(kly_anim_mesh_morph_count(mesh), step == 1 ? 3 : 2);
        }
        if (!inst) continue;
        KlyMat4 pal[2];
        palette_for(0.5f, pal);
        float w[3] = { 0.5f, 0.25f, 1.0f };
        kly_skin_instance_update(inst, pal, w);
        uint64_t up0 = kly_skin_gpu_rebake_bytes(sg);
        kly_rhi_frame_begin(rhi);
        KLY_EXPECT_EQ_INT(kly_skin_gpu_execute(sg), 1);
        kly_rhi_frame_end(rhi);
        kly_rhi_wait_idle(rhi);
        uint64_t up = kly_skin_gpu_rebake_bytes(sg) - up0;
        /* the first frame uploads nothing new; then rest, skin and morphs; then morphs only */
        if (step == 0) KLY_EXPECT_EQ_U64(up, 0);
        if (step == 1) KLY_EXPECT(up > (uint64_t)72 * (48 + 24));
        if (step == 2) KLY_EXPECT_EQ_U64(up, sizeof(uint32_t) * 73 + sizeof(KlyMorphEntry) * kly_anim_mesh_morph_offsets(mesh)[72]);
        readback(rhi, kly_skin_instance_vertices(inst), sizeof gv, gv);
        kly_anim_deform(mesh, w, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ cpu, NULL, NULL });
        uint32_t off = 0;
        for (uint32_t v = 0; v < 72; v++) off += !kly_v3_near(kly_v3(gv[v].px, gv[v].py, gv[v].pz), cpu[v], 2e-5f);
        KLY_EXPECT_EQ_INT(off, 0);
    }
    if (inst) kly_skin_instance_destroy(sg, inst);
    kly_skin_gpu_destroy(sg);
    kly_anim_mesh_destroy(mesh);
    if (r) kly_renderer_destroy(r);
    if (rhi) gpu_done(rhi);
}

/* Eight influences (a second stream): GPU and CPU agree, and match four. */
KLY_TEST(anim_gpu_eight_influences_match_cpu) {
    Tube t4, t8;
    KlyAnimMesh *m4 = tube_mesh_ex(&t4, false), *m8 = tube_mesh_ex(&t8, true);
    KLY_REQUIRE(m4 && m8 && kly_anim_mesh_skin2(m8) && !kly_anim_mesh_skin2(m4));
    KlyMat4 pal[2];
    palette_for(0.7f, pal);
    KlyVec3 c4[72], c8[72];
    for (int mode = 0; mode < 2; mode++) {
        KlySkinningMode sm = mode ? KLY_SKINNING_DUAL_QUATERNION : KLY_SKINNING_LINEAR;
        kly_anim_deform(m4, NULL, pal, sm, &(KlyDeformOut){ c4, NULL, NULL });
        kly_anim_deform(m8, NULL, pal, sm, &(KlyDeformOut){ c8, NULL, NULL });
        for (uint32_t v = 0; v < 72; v++) KLY_EXPECT(kly_v3_near(c4[v], c8[v], 1e-5f));
    }
    KlyRhi *rhi = gpu();
    if (rhi) {
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        KlySkinGpu *sg = kly_skin_gpu_create(r);
        KLY_REQUIRE(sg);
        KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .roughness = 0.5f, .base_color_texture = KLY_BINDLESS_NONE };
        KlySkinInstance *inst = kly_skin_instance_create(sg, m8, &mat, 1, KLY_SKINNING_LINEAR);
        KLY_REQUIRE(inst);
        KlyGpuVertex gv[72];
        for (int mode = 0; mode < 2; mode++) {
            KlySkinningMode sm = mode ? KLY_SKINNING_DUAL_QUATERNION : KLY_SKINNING_LINEAR;
            kly_skin_instance_set_mode(inst, sm);
            float w0[2] = { 0, 0 };
            kly_skin_instance_update(inst, pal, w0);
            kly_rhi_frame_begin(rhi);
            kly_skin_gpu_execute(sg);
            kly_rhi_frame_end(rhi);
            kly_rhi_wait_idle(rhi);
            readback(rhi, kly_skin_instance_vertices(inst), sizeof gv, gv);
            kly_anim_deform(m8, NULL, pal, sm, &(KlyDeformOut){ c8, NULL, NULL });
            for (uint32_t v = 0; v < 72; v++) KLY_EXPECT(kly_v3_near(kly_v3(gv[v].px, gv[v].py, gv[v].pz), c8[v], 2e-5f));
        }
        kly_skin_instance_destroy(sg, inst);
        kly_skin_gpu_destroy(sg);
        kly_renderer_destroy(r);
        gpu_done(rhi);
    }
    kly_anim_mesh_destroy(m4);
    kly_anim_mesh_destroy(m8);
}

/* Centres of rotation (mode 2): GPU and CPU agree with morphs, with four
 * and eight influences, across mode switches on one instance (the palette
 * layout follows the mode); a mesh without centres in that mode skins
 * linearly on both. */
KLY_TEST(anim_gpu_center_of_rotation_matches_cpu) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlySkinGpu *sg = kly_skin_gpu_create(r);
    KLY_REQUIRE(sg);
    KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .roughness = 0.5f, .base_color_texture = KLY_BINDLESS_NONE };
    for (int eight = 0; eight < 2; eight++) {
        Tube t;
        KlyAnimMesh *plain = tube_mesh_ex(&t, eight != 0);
        KLY_REQUIRE(plain);
        static KlyVec3 centers[72], bulge[72];
        KLY_REQUIRE(kly_anim_compute_centers(t.pos, t.vc, t.idx, t.ic, t.skin, eight ? t.skin2 : NULL, 0.0f, centers));
        for (uint32_t v = 0; v < 72; v++) bulge[v] = kly_v3(t.pos[v].x * 0.5f, 0, t.pos[v].z * 0.5f);
        static const char *joints[2] = { "base", "tip" };
        KlyMorphTargetDesc morph = { "bulge", 0, NULL, bulge, NULL, NULL, 0, 0, -1, 0 };
        KlyAnimMeshDesc d = { 0 };
        d.name = "tube cor";
        d.id = 43;
        d.geometry = (KlyMeshData){ .positions = t.pos, .vertex_count = t.vc, .indices = t.idx, .index_count = t.ic };
        d.skin = t.skin;
        d.skin2 = eight ? t.skin2 : NULL;
        d.joints = (KlySkinDesc){ 2, joints, NULL };
        d.morphs = &morph;
        d.morph_count = 1;
        d.centers = centers;
        KlyAnimMesh *mesh = kly_anim_mesh_create(&d);
        KLY_REQUIRE(mesh && kly_anim_mesh_centers(mesh));
        KlySkinInstance *inst = kly_skin_instance_create(sg, mesh, &mat, 1, KLY_SKINNING_CENTER_OF_ROTATION);
        KlySkinInstance *pinst = kly_skin_instance_create(sg, plain, &mat, 1, KLY_SKINNING_CENTER_OF_ROTATION);
        KLY_REQUIRE(inst && pinst);
        KlyGpuVertex gv[72];
        KlyVec3 cpu[72];
        static const KlySkinningMode seq[4] = { KLY_SKINNING_CENTER_OF_ROTATION, KLY_SKINNING_LINEAR, KLY_SKINNING_CENTER_OF_ROTATION,
                                                KLY_SKINNING_DUAL_QUATERNION };
        for (int step = 0; step < 4; step++) {
            KlyMat4 pal[2];
            palette_for(0.5f + 0.35f * (float)step, pal);
            float w[1] = { 0.3f * (float)step };
            kly_skin_instance_set_mode(inst, seq[step]);
            kly_skin_instance_update(inst, pal, w);
            kly_skin_instance_update(pinst, pal, NULL);
            kly_rhi_frame_begin(rhi);
            KLY_EXPECT_EQ_INT(kly_skin_gpu_execute(sg), 2);
            kly_rhi_frame_end(rhi);
            kly_rhi_wait_idle(rhi);
            readback(rhi, kly_skin_instance_vertices(inst), sizeof gv, gv);
            kly_anim_deform(mesh, w, pal, seq[step], &(KlyDeformOut){ cpu, NULL, NULL });
            KlyAabb bb = kly_skin_instance_bounds(inst);
            for (uint32_t v = 0; v < 72; v++) {
                KlyVec3 g = kly_v3(gv[v].px, gv[v].py, gv[v].pz);
                KLY_EXPECT(kly_v3_near(g, cpu[v], 2e-5f));
                KLY_EXPECT(kly_aabb_contains(bb, (KlyAabb){ g, g }));
            }
            /* no centres: linear, on the GPU as on the CPU */
            readback(rhi, kly_skin_instance_vertices(pinst), sizeof gv, gv);
            kly_anim_deform(plain, NULL, pal, KLY_SKINNING_LINEAR, &(KlyDeformOut){ cpu, NULL, NULL });
            for (uint32_t v = 0; v < 72; v++) KLY_EXPECT(kly_v3_near(kly_v3(gv[v].px, gv[v].py, gv[v].pz), cpu[v], 2e-5f));
        }
        kly_skin_instance_destroy(sg, pinst);
        kly_skin_instance_destroy(sg, inst);
        kly_anim_mesh_destroy(mesh);
        kly_anim_mesh_destroy(plain);
    }
    kly_skin_gpu_destroy(sg);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;
static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

KLY_TEST(anim_gpu_skinned_zone_draws) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 64 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlySkinGpu *sg = kly_skin_gpu_create(r);
    Tube tube;
    KlyAnimMesh *mesh = tube_mesh(&tube);
    KlyMaterialDesc mat = { .base_color = { 1, 0, 0, 1 }, .roughness = 1, .base_color_texture = KLY_BINDLESS_NONE,
                            .flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED | KLY_RENDER_MATERIAL_UNLIT };
    KlySkinInstance *inst = kly_skin_instance_create(sg, mesh, &mat, 1, KLY_SKINNING_LINEAR);
    KlyBuffer px = kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = W * H * 4, .memory = KLY_MEMORY_READBACK, .name = "px" });
    KlyRenderGraph *g = kly_rg_create(rhi);
    uint32_t lit[2] = { 0, 0 };
    for (int frame = 0; frame < 2; frame++) {
        KlyMat4 pal[2];
        palette_for(frame ? 1.2f : 0.0f, pal);
        kly_skin_instance_update(inst, pal, NULL);
        kly_rhi_frame_begin(rhi);
        kly_skin_gpu_execute(sg); /* before the views that draw it */
        kly_rg_reset(g);
        KlyViewZone vz = { kly_skin_instance_zone(inst), { 0, 0, 0 }, 0, false };
        KlyRenderView view = {
            .view = kly_mat4_look_at(kly_v3(3, 1, 0), kly_v3(3, 1, -5), kly_v3(0, 1, 0)),
            .proj = kly_mat4_perspective(50 * KLY_DEG2RAD, 1.0f, 0.1f, 50.0f),
            .width = W, .height = H,
            .clear_color = { 0, 0, 0, 1 },
            .sun_direction = { 0, 1, 0 }, .sun_color = { 1, 1, 1 }, .ambient = { 0.5f, 0.5f, 0.5f },
            .zones = &vz, .zone_count = 1, .cull_flags = KLY_CULL_FRUSTUM,
        };
        KlyViewOutputs vo = kly_render_add_view(g, r, &view, "main");
        CopyTex d = { vo.color, kly_rg_import_buffer(g, "readback", px, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
        KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
        kly_rg_use_texture(g, p, vo.color, KLY_RHI_ACCESS_TRANSFER_READ);
        kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
        KlySyncPoint sp = kly_rg_execute(g);
        kly_rhi_frame_end(rhi);
        kly_rhi_sync_wait(rhi, sp);
        const uint8_t *img = kly_rhi_buffer_map(rhi, px);
        /* the left half: the bent tip swings to -X (the camera's left) */
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W / 2; x++) lit[frame] += img[(y * W + x) * 4] > 100;
    }
    /* straight: nothing at the far left; bent: the tip shows there */
    KLY_EXPECT(lit[1] > lit[0]);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
    kly_skin_instance_destroy(sg, inst);
    kly_skin_gpu_destroy(sg);
    kly_anim_mesh_destroy(mesh);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}
