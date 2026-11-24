/* Render tests: zone cooking (instancing, merging, clusters, determinism),
 * HLOD baking, CPU culling reference; then GPU culling and the forward
 * renderer on a headless device. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/render_view.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Mesh helpers ----------------------------------------------------------- */

typedef struct TestMesh {
    KlyVec3 *pos, *nrm;
    KlyVec2 *uv;
    uint32_t *idx;
    uint32_t nv, ni;
    KlySubmesh subs[4];
    uint32_t nsub;
} TestMesh;

static void mesh_free(TestMesh *m) {
    kly_free(m->pos);
    kly_free(m->nrm);
    kly_free(m->uv);
    kly_free(m->idx);
}

static KlyMeshData mesh_view(const TestMesh *m) {
    return (KlyMeshData){ .positions = m->pos, .normals = m->nrm, .uvs = m->uv, .vertex_count = m->nv,
                          .indices = m->idx, .index_count = m->ni, .submeshes = m->nsub ? m->subs : NULL,
                          .submesh_count = m->nsub };
}

/* Axis-aligned box centred on the origin, outward normals, CCW front faces. */
static TestMesh make_box(KlyVec3 half) {
    TestMesh m = { 0 };
    m.nv = 24;
    m.ni = 36;
    m.pos = KLY_NEW_ARRAY(KlyVec3, 24);
    m.nrm = KLY_NEW_ARRAY(KlyVec3, 24);
    m.uv = KLY_NEW_ARRAY(KlyVec2, 24);
    m.idx = KLY_NEW_ARRAY(uint32_t, 36);
    static const float faces[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int f = 0; f < 6; f++) {
        KlyVec3 n = kly_v3(faces[f][0], faces[f][1], faces[f][2]);
        KlyVec3 u = fabsf(n.y) > 0.5f ? kly_v3(1, 0, 0) : kly_v3(0, 1, 0);
        KlyVec3 v = kly_v3_cross(n, u);
        for (int k = 0; k < 4; k++) {
            float su = (k == 1 || k == 2) ? 1.0f : -1.0f, sv = (k >= 2) ? 1.0f : -1.0f;
            KlyVec3 p = kly_v3_add(n, kly_v3_add(kly_v3_scale(u, su), kly_v3_scale(v, sv)));
            m.pos[f * 4 + k] = kly_v3_mul(p, half);
            m.nrm[f * 4 + k] = n;
            m.uv[f * 4 + k] = kly_v2(su * 0.5f + 0.5f, sv * 0.5f + 0.5f);
        }
        /* Winding: (u, v, n) is right-handed, so 0,1,2 is CCW seen from outside. */
        uint32_t b = (uint32_t)f * 4;
        uint32_t tri[6] = { b, b + 1, b + 2, b, b + 2, b + 3 };
        memcpy(&m.idx[f * 6], tri, sizeof tri);
    }
    return m;
}

/* n x n quads in the XZ plane (y up), [0, size]^2, material split at x = size/2. */
static TestMesh make_grid(uint32_t n, float size, float bump) {
    TestMesh m = { 0 };
    m.nv = (n + 1) * (n + 1);
    m.ni = n * n * 6;
    m.pos = KLY_NEW_ARRAY(KlyVec3, m.nv);
    m.nrm = KLY_NEW_ARRAY(KlyVec3, m.nv);
    m.uv = KLY_NEW_ARRAY(KlyVec2, m.nv);
    m.idx = KLY_NEW_ARRAY(uint32_t, m.ni);
    for (uint32_t z = 0; z <= n; z++) {
        for (uint32_t x = 0; x <= n; x++) {
            float fx = (float)x / n, fz = (float)z / n;
            m.pos[z * (n + 1) + x] = kly_v3(fx * size, bump * sinf(fx * 6.0f) * cosf(fz * 5.0f), fz * size);
            m.nrm[z * (n + 1) + x] = kly_v3(0, 1, 0);
            m.uv[z * (n + 1) + x] = kly_v2(fx, fz);
        }
    }
    uint32_t w = 0;
    for (uint32_t half = 0; half < 2; half++) {
        uint32_t first = w;
        for (uint32_t z = 0; z < n; z++) {
            for (uint32_t x = half * n / 2; x < (half + 1) * n / 2; x++) {
                uint32_t a = z * (n + 1) + x, b = a + 1, c = a + n + 1, d = c + 1;
                uint32_t t[6] = { a, c, b, b, c, d };
                memcpy(&m.idx[w], t, sizeof t);
                w += 6;
            }
        }
        m.subs[half] = (KlySubmesh){ first, w - first, half };
    }
    m.nsub = 2;
    return m;
}

static KlyMat4 at(float x, float y, float z) { return kly_mat4_translate(kly_v3(x, y, z)); }

/* ---- Zone cooking ------------------------------------------------------------- */

typedef struct Scene {
    TestMesh box, grid, slab;
    KlyCookMesh meshes[3];
    KlyCookInstance inst[6];
    KlyMaterialDesc mats[3];
    KlyZoneCookDesc desc;
} Scene;

/* Box instanced 3x (material 0); grid once (materials 0 and 1); slab twice
 * but with a threshold of 3 so it is merged (material 2, double-sided). */
static void scene_init(Scene *s) {
    memset(s, 0, sizeof *s);
    s->box = make_box(kly_v3(1, 1, 1));
    s->grid = make_grid(32, 16, 0.5f);
    s->slab = make_box(kly_v3(4, 0.25f, 4));
    s->slab.subs[0] = (KlySubmesh){ 0, 36, 2 };
    s->slab.nsub = 1;
    s->meshes[0] = (KlyCookMesh){ 1001, mesh_view(&s->box) };
    s->meshes[1] = (KlyCookMesh){ 1002, mesh_view(&s->grid) };
    s->meshes[2] = (KlyCookMesh){ 1003, mesh_view(&s->slab) };
    s->inst[0] = (KlyCookInstance){ 0, at(2, 1, 2), 501 };
    s->inst[1] = (KlyCookInstance){ 1, at(0, 0, 0), 502 };
    s->inst[2] = (KlyCookInstance){ 0, at(6, 1, 2), 503 };
    s->inst[3] = (KlyCookInstance){ 2, at(8, -1, 8), 504 };
    s->inst[4] = (KlyCookInstance){ 0, kly_mat4_trs(kly_v3(10, 1, 10), kly_quat_axis_angle(kly_v3(0, 1, 0), 0.7f), kly_v3(2, 2, 2)), 505 };
    s->inst[5] = (KlyCookInstance){ 2, at(8, 4, 8), 506 };
    s->mats[0] = (KlyMaterialDesc){ .base_color = { 1, 0, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    s->mats[1] = (KlyMaterialDesc){ .base_color = { 0, 1, 0, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    s->mats[2] = (KlyMaterialDesc){ .base_color = { 0, 0, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE,
                                    .flags = KLY_MATERIAL_DOUBLE_SIDED };
    s->desc = (KlyZoneCookDesc){ .meshes = s->meshes, .mesh_count = 3, .instances = s->inst, .instance_count = 6,
                                 .materials = s->mats, .material_count = 3, .instancing_threshold = 3 };
}

static void scene_free(Scene *s) {
    mesh_free(&s->box);
    mesh_free(&s->grid);
    mesh_free(&s->slab);
}

KLY_TEST(render_cook_instances_and_merges) {
    Scene s;
    scene_init(&s);
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&s.desc, &b));
    KLY_EXPECT_EQ_INT(b.instanced_mesh_count, 1);
    KLY_EXPECT_EQ_INT(b.merged_mesh_count, 2);
    /* Groups sorted by (pipeline key, material): opaque 0, opaque 1, double-sided 2. */
    KLY_REQUIRE(b.group_count == 3);
    KLY_EXPECT(b.groups[0].material == 0 && b.groups[1].material == 1 && b.groups[2].material == 2);
    KLY_EXPECT_EQ_U64(b.groups[2].pipeline_key, KLY_MATERIAL_DOUBLE_SIDED);
    /* Material 0: merged grid half + one instanced draw of 3 boxes. */
    KLY_EXPECT_EQ_INT(b.groups[0].draw_count, 2);
    const KlyDrawIndexedIndirect *box_draw = &b.draws[b.groups[0].first_draw + 1];
    KLY_EXPECT_EQ_INT(box_draw->instance_count, 3);
    KLY_EXPECT_EQ_INT(box_draw->index_count, 36);
    for (uint32_t i = 0; i < 3; i++) KLY_EXPECT(b.instance_guids[box_draw->first_instance + i] != 0);
    /* Merged instances: one identity instance per group with merged geometry. */
    uint32_t merged_draws = 0;
    for (uint32_t gi = 0; gi < b.group_count; gi++) {
        const KlyDrawIndexedIndirect *d = &b.draws[b.groups[gi].first_draw];
        if (d->instance_count == 1 && b.instance_guids[d->first_instance] == 0) merged_draws++;
    }
    KLY_EXPECT_EQ_INT(merged_draws, 3);
    KLY_EXPECT_EQ_INT(b.instance_count, 3 + 3);
    /* Merged geometry is pre-transformed: the slab copy at y = 4 is in zone space. */
    bool found_high = false;
    for (uint32_t v = 0; v < b.vertex_count; v++) found_high |= fabsf(b.vertices[v].py - 4.25f) < 1e-5f;
    KLY_EXPECT(found_high);
    KLY_EXPECT_NEAR(b.bounds.max.y, 4.25, 1e-4);
    KLY_EXPECT_NEAR(b.bounds.min.y, -1.25, 1e-4);
    kly_zone_batch_free(&b);
    scene_free(&s);
}

KLY_TEST(render_cook_clusters_cover_geometry) {
    Scene s;
    scene_init(&s);
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&s.desc, &b));
    uint32_t total = 0;
    for (uint32_t c = 0; c < b.cluster_count; c++) {
        const KlyGpuCluster *cl = &b.clusters[c];
        KLY_EXPECT(cl->index_count > 0 && cl->index_count <= 128 * 3 && cl->index_count % 3 == 0);
        total += cl->index_count;
        for (uint32_t k = 0; k < cl->index_count; k++) {
            const KlyGpuVertex *v = &b.vertices[b.indices[cl->first_index + k]];
            float dx = v->px - cl->center[0], dy = v->py - cl->center[1], dz = v->pz - cl->center[2];
            KLY_EXPECT(sqrtf(dx * dx + dy * dy + dz * dz) <= cl->radius * 1.001f + 1e-4f);
            KLY_EXPECT(v->px >= cl->aabb_min[0] && v->px <= cl->aabb_max[0]);
            KLY_EXPECT(v->py >= cl->aabb_min[1] && v->py <= cl->aabb_max[1]);
        }
    }
    KLY_EXPECT_EQ_INT(total, b.index_count); /* clusters partition the index buffer */
    /* 32x32 grid = 2048 triangles in two materials: at least 16 clusters. */
    KLY_EXPECT(b.cluster_count >= 16 + 1 + 1);
    /* Each group's static draws cover exactly its items' clusters. */
    for (uint32_t gi = 0; gi < b.group_count; gi++) {
        const KlyDrawGroup *g = &b.groups[gi];
        uint64_t item_tris = 0, draw_tris = 0;
        for (uint32_t i = 0; i < g->item_count; i++) item_tris += b.clusters[b.items[g->first_item + i].cluster].index_count / 3;
        for (uint32_t d = 0; d < g->draw_count; d++) {
            const KlyDrawIndexedIndirect *dr = &b.draws[g->first_draw + d];
            draw_tris += (uint64_t)dr->index_count / 3 * dr->instance_count;
        }
        KLY_EXPECT_EQ_U64(item_tris, draw_tris);
    }
    kly_zone_batch_free(&b);
    scene_free(&s);
}

KLY_TEST(render_cook_picks_source_entities) {
    Scene s;
    scene_init(&s);
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&s.desc, &b));
    /* Instanced: the instance's own GUID. */
    const KlyDrawIndexedIndirect *box_draw = &b.draws[b.groups[0].first_draw + 1];
    KLY_EXPECT_EQ_U64(kly_zone_batch_pick(&b, box_draw->first_instance + 1, 0), 503);
    /* Merged: by vertex. Both slab copies are merged into group 2. */
    const KlyDrawIndexedIndirect *slab = &b.draws[b.groups[2].first_draw];
    uint32_t v_low = b.indices[slab->first_index];
    uint64_t g = kly_zone_batch_pick(&b, slab->first_instance, v_low);
    KLY_EXPECT(g == 504 || g == 506);
    uint32_t seen504 = 0, seen506 = 0;
    for (uint32_t k = 0; k < slab->index_count; k++) {
        uint32_t v = b.indices[slab->first_index + k];
        uint64_t guid = kly_zone_batch_pick(&b, slab->first_instance, v);
        bool high = b.vertices[v].py > 2.0f;
        if (guid == 506) {
            seen506++;
            KLY_EXPECT(high);
        }
        if (guid == 504) {
            seen504++;
            KLY_EXPECT(!high);
        }
    }
    KLY_EXPECT_EQ_INT(seen504 + seen506, slab->index_count);
    KLY_EXPECT(seen504 > 0 && seen506 > 0);
    KLY_EXPECT_EQ_U64(kly_zone_batch_pick(&b, 0, 0xffffff), 0);
    kly_zone_batch_free(&b);
    scene_free(&s);
}

KLY_TEST(render_cook_is_deterministic_and_relocatable) {
    Scene s;
    scene_init(&s);
    KlyZoneBatch a, b;
    KLY_REQUIRE(kly_zone_cook(&s.desc, &a));
    KLY_REQUIRE(kly_zone_cook(&s.desc, &b));
    KLY_EXPECT_EQ_U64(a.blob_size, b.blob_size);
    KLY_EXPECT(memcmp(a.blob, b.blob, a.blob_size) == 0);
    KLY_EXPECT_EQ_U64(kly_zone_batch_hash(&a), kly_zone_batch_hash(&b));
    /* Load from a copy (as if memory-mapped from disk). */
    void *copy = kly_alloc_aligned(a.blob_size, 16);
    memcpy(copy, a.blob, a.blob_size);
    KlyZoneBatch c;
    KLY_REQUIRE(kly_zone_batch_load(copy, a.blob_size, &c));
    KLY_EXPECT(!c.owns_blob);
    KLY_EXPECT_EQ_INT(c.cluster_count, a.cluster_count);
    KLY_EXPECT(memcmp(c.items, a.items, sizeof(KlyDrawItem) * a.item_count) == 0);
    KLY_EXPECT_EQ_U64(kly_zone_batch_hash(&c), kly_zone_batch_hash(&a));
    kly_zone_batch_free(&c); /* does not free the caller's memory */
    /* Corruption is rejected rather than trusted. */
    KlyGpuCluster *cl = (KlyGpuCluster *)((uint8_t *)copy + ((const uint8_t *)a.clusters - (const uint8_t *)a.blob));
    cl->first_index = 0xfffffff0u;
    KLY_EXPECT(!kly_zone_batch_load(copy, a.blob_size, &c));
    KLY_EXPECT(!kly_zone_batch_load(copy, a.blob_size - 16, &c));
    kly_free_aligned(copy);
    /* A different input order is a different (but valid) batch. */
    KlyCookInstance swap = s.inst[0];
    s.inst[0] = s.inst[2];
    s.inst[2] = swap;
    KLY_REQUIRE(kly_zone_cook(&s.desc, &c));
    KLY_EXPECT(kly_zone_batch_hash(&c) != kly_zone_batch_hash(&a));
    kly_zone_batch_free(&c);
    kly_zone_batch_free(&a);
    kly_zone_batch_free(&b);
    scene_free(&s);
}

KLY_TEST(render_cook_rejects_bad_input) {
    TestMesh m = make_box(kly_v3(1, 1, 1));
    m.idx[5] = 99;
    KlyCookMesh cm = { 1, mesh_view(&m) };
    KlyCookInstance in = { 0, kly_mat4_identity(), 1 };
    KlyZoneBatch b;
    kly_log_set_stderr(false);
    KLY_EXPECT(!kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &in, .instance_count = 1 }, &b));
    in.mesh = 3;
    m.idx[5] = 0;
    KLY_EXPECT(!kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &in, .instance_count = 1 }, &b));
    kly_log_set_stderr(true);
    /* Empty zone: valid, nothing to draw. */
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ 0 }, &b));
    KLY_EXPECT_EQ_INT(b.group_count, 0);
    kly_zone_batch_free(&b);
    mesh_free(&m);
}

/* ---- HLOD ----------------------------------------------------------------------- */

static uint32_t tri_count(const KlyHlodMesh *m) { return m->index_count / 3; }

KLY_TEST(render_hlod_simplifies_deterministically) {
    TestMesh g = make_grid(64, 32, 1.0f);
    KlyHlodSource src = { mesh_view(&g), at(0, 0, 0) };
    KlyHlodDesc d = { .sources = &src, .source_count = 1, .target_ratio = 0.1f };
    KlyHlodMesh a, b;
    KLY_REQUIRE(kly_hlod_bake(&d, &a));
    KLY_REQUIRE(kly_hlod_bake(&d, &b));
    KLY_EXPECT(tri_count(&a) < 8192 / 4);
    KLY_EXPECT(tri_count(&a) > 50);
    KLY_EXPECT(a.error > 0 && a.error < 0.01f * 45.3f + 1e-4f); /* within 1% of the extent */
    KLY_EXPECT_EQ_U64(kly_hlod_mesh_hash(&a), kly_hlod_mesh_hash(&b));
    /* Both materials survive, as separate submeshes. */
    KLY_REQUIRE(a.submesh_count == 2);
    KLY_EXPECT(a.submeshes[0].material == 0 && a.submeshes[1].material == 1);
    KLY_EXPECT_EQ_INT(a.submeshes[0].index_count + a.submeshes[1].index_count, a.index_count);
    KLY_EXPECT_NEAR(a.bounds.min.x, 0, 1e-4);
    KLY_EXPECT_NEAR(a.bounds.max.x, 32, 1e-4);
    for (uint32_t i = 0; i < a.index_count; i++) KLY_EXPECT(a.indices[i] < a.vertex_count);
    kly_hlod_mesh_free(&a);
    kly_hlod_mesh_free(&b);
    mesh_free(&g);
}

KLY_TEST(render_hlod_parent_levels_accumulate_error) {
    TestMesh g = make_grid(48, 16, 1.0f);
    KlyHlodMesh kids[4];
    for (int i = 0; i < 4; i++) {
        KlyHlodSource src = { mesh_view(&g), at((float)(i % 2) * 16, 0, (float)(i / 2) * 16) };
        KLY_REQUIRE(kly_hlod_bake(&(KlyHlodDesc){ .sources = &src, .source_count = 1, .target_ratio = 0.25f }, &kids[i]));
    }
    float worst = 0;
    uint32_t kid_tris = 0;
    for (int i = 0; i < 4; i++) {
        worst = fmaxf(worst, kids[i].error);
        kid_tris += tri_count(&kids[i]);
    }
    KlyHlodMesh parent;
    KLY_REQUIRE(kly_hlod_bake_parent(kids, 4, &(KlyHlodDesc){ .target_ratio = 0.25f }, &parent));
    KLY_EXPECT(parent.error >= worst);
    KLY_EXPECT(tri_count(&parent) < kid_tris / 2);
    KLY_EXPECT_NEAR(parent.bounds.max.x, 32, 1e-3);
    /* Screen-space error picks coarser levels further away. */
    float errors[2] = { worst, parent.error };
    float fov = 60 * KLY_DEG2RAD;
    KLY_EXPECT_EQ_INT(kly_hlod_select(errors, 2, 1e6f, fov, 1080, 1.0f), 1);
    KLY_EXPECT_EQ_INT(kly_hlod_select(errors, 2, 0.01f, fov, 1080, 1.0f), -1);
    float px = kly_hlod_screen_error(1.0f, 10.0f, fov, 1080);
    KLY_EXPECT_NEAR(px, 1080 / (2 * 10 * tanf(fov / 2)), 1e-3);
    kly_hlod_mesh_free(&parent);
    for (int i = 0; i < 4; i++) kly_hlod_mesh_free(&kids[i]);
    mesh_free(&g);
}

KLY_TEST(render_hlod_locks_block_bounds) {
    TestMesh g = make_grid(40, 20, 0.8f);
    KlyHlodSource src = { mesh_view(&g), at(0, 0, 0) };
    KlyHlodDesc d = { .sources = &src, .source_count = 1, .target_ratio = 0.05f, .target_error = 10.0f,
                      .lock_bounds = true, .bounds = { kly_v3(0, -10, 0), kly_v3(20, 10, 20) } };
    KlyHlodMesh m;
    KLY_REQUIRE(kly_hlod_bake(&d, &m));
    /* Every source vertex on the block's x/z faces is still there, so the
     * neighbouring block's HLOD meets it without cracks. */
    uint32_t missing = 0, border = 0;
    for (uint32_t v = 0; v < g.nv; v++) {
        KlyVec3 p = g.pos[v];
        if (p.x != 0 && p.x != 20 && p.z != 0 && p.z != 20) continue;
        border++;
        bool found = false;
        for (uint32_t k = 0; k < m.vertex_count && !found; k++) found = kly_v3_near(m.positions[k], p, 1e-6f);
        missing += !found;
    }
    KLY_EXPECT(border == 160);
    KLY_EXPECT_EQ_INT(missing, 0);
    kly_hlod_mesh_free(&m);
    /* Empty input bakes to nothing (empty cells contribute nothing). */
    KLY_REQUIRE(kly_hlod_bake(&(KlyHlodDesc){ 0 }, &m));
    KLY_EXPECT_EQ_INT(m.index_count, 0);
    kly_hlod_mesh_free(&m);
    mesh_free(&g);
}

/* ---- CPU culling reference ------------------------------------------------------ */

static KlyMat4 look(KlyVec3 eye, KlyVec3 target) { return kly_mat4_look_at(eye, target, kly_v3(0, 1, 0)); }

KLY_TEST(render_cull_cpu_frustum_and_cone) {
    TestMesh box = make_box(kly_v3(1, 1, 1));
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyCookInstance in[2] = { { 0, at(0, 0, -10), 1 }, { 0, at(0, 0, 10), 2 } };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = in, .instance_count = 2 }, &b));
    KLY_REQUIRE(b.item_count >= 2);
    /* Camera at the origin looking down -Z: the box at z=-10 is visible, z=+10 is behind. */
    KlyMat4 vp = kly_mat4_mul(kly_mat4_perspective(1.0f, 1.0f, 0.1f, 100.0f), look(kly_v3(0, 0, 0), kly_v3(0, 0, -1)));
    KlyCullView v = { .view_proj = vp, .flags = KLY_CULL_FRUSTUM };
    uint32_t vis_front = 0, vis_back = 0;
    for (uint32_t i = 0; i < b.item_count; i++) {
        bool vis = kly_cull_item_cpu(&b, &v, NULL, i, NULL);
        if (b.instance_guids[b.items[i].instance] == 1) vis_front += vis;
        else vis_back += vis;
    }
    KLY_EXPECT(vis_front > 0);
    KLY_EXPECT_EQ_INT(vis_back, 0);
    /* The zone offset moves everything: shift by +20 in z and the back box is in front. */
    v.zone_offset = kly_v3(0, 0, -20);
    vis_back = 0;
    for (uint32_t i = 0; i < b.item_count; i++) {
        if (b.instance_guids[b.items[i].instance] == 2) vis_back += kly_cull_item_cpu(&b, &v, NULL, i, NULL);
    }
    KLY_EXPECT(vis_back > 0);
    kly_zone_batch_free(&b);
    mesh_free(&box);

    /* Cone culling: a single quad facing away from the camera. */
    KlyVec3 qp[4] = { { -1, -1, 0 }, { 1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 } };
    KlyVec3 qn[4] = { { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 } };
    uint32_t qi[6] = { 0, 2, 1, 0, 3, 2 }; /* CCW seen from -Z */
    KlyCookMesh quad = { 2, { .positions = qp, .normals = qn, .vertex_count = 4, .indices = qi, .index_count = 6 } };
    KlyCookInstance qin = { 0, at(0, 0, -5), 7 };
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &quad, .mesh_count = 1, .instances = &qin, .instance_count = 1 }, &b));
    KLY_REQUIRE(b.item_count == 1);
    KLY_EXPECT(b.clusters[0].cone_cutoff < 1.0f);
    v = (KlyCullView){ .view_proj = vp, .flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE };
    /* The quad faces -Z, i.e. away from a camera at the origin looking at it from +Z. */
    KLY_EXPECT(!kly_cull_item_cpu(&b, &v, NULL, 0, NULL));
    v.flags = KLY_CULL_FRUSTUM;
    KLY_EXPECT(kly_cull_item_cpu(&b, &v, NULL, 0, NULL));
    kly_zone_batch_free(&b);
}

KLY_TEST(render_hiz_cpu_pyramid_and_occlusion) {
    enum { W = 37, H = 20 };
    float *depth = KLY_NEW_ARRAY(float, W * H);
    for (int i = 0; i < W * H; i++) depth[i] = 1.0f;
    depth[19 * W + 36] = 0.25f; /* odd corner texel */
    KlyHizPyramid p;
    kly_hiz_build_cpu(depth, W, H, &p);
    KLY_EXPECT_EQ_INT(p.mips, 6); /* 37 -> 18 -> 9 -> 4 -> 2 -> 1 */
    KLY_EXPECT_EQ_INT(kly_hiz_mip_count(1, 1), 1);
    KLY_EXPECT(p.levels[p.mips - 1][0] == 1.0f);
    kly_hiz_free(&p);
    /* A wall at depth 0.2 over the left half of the screen. */
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) depth[y * W + x] = x < W / 2 ? 0.2f : 1.0f;
    }
    kly_hiz_build_cpu(depth, W, H, &p);
    KLY_EXPECT(p.levels[1][0] == 0.2f);
    TestMesh box = make_box(kly_v3(0.5f, 0.5f, 0.5f));
    KlyCookMesh cm = { 1, mesh_view(&box) };
    /* Far boxes at x=-6 (behind the wall) and x=+6 (in the open). */
    KlyCookInstance in[2] = { { 0, at(-6, 0, -30), 1 }, { 0, at(6, 0, -30), 2 } };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = in, .instance_count = 2 }, &b));
    KlyMat4 vp = kly_mat4_mul(kly_mat4_perspective(1.2f, (float)W / H, 0.1f, 100.0f), look(kly_v3(0, 0, 0), kly_v3(0, 0, -1)));
    KlyCullView v = { .view_proj = vp, .flags = KLY_CULL_FRUSTUM | KLY_CULL_HIZ, .hiz_width = W, .hiz_height = H, .hiz_mips = p.mips };
    for (uint32_t i = 0; i < b.item_count; i++) {
        bool vis = kly_cull_item_cpu(&b, &v, &p, i, NULL);
        KLY_EXPECT_EQ_INT(vis, b.instance_guids[b.items[i].instance] == 2);
    }
    kly_hiz_free(&p);
    kly_zone_batch_free(&b);
    mesh_free(&box);
    kly_free(depth);
}
