/* Render tests: zone cooking (instancing, merging, clusters, determinism),
 * HLOD baking, CPU culling reference; then GPU culling and the forward
 * renderer on a headless device. */
#include "kly_test.h"
#include "kly/log.h"
#include "kly/mem.h"
#include "kly/render.h"
#include "kly/thread.h"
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
                                    .flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED };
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
    KLY_EXPECT_EQ_U64(b.groups[2].pipeline_key, KLY_RENDER_MATERIAL_DOUBLE_SIDED);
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

/* Material atlases: one atlas material for the opaque sources, charts
 * inside the atlas, the source colours (and textures) baked where the
 * triangles land, transparent sources kept; deterministic. */
KLY_TEST(render_hlod_atlas_bakes_materials) {
    TestMesh g = make_grid(32, 16, 1.0f); /* materials 0 (x < 8) and 1 */
    TestMesh box = make_box(kly_v3(1, 1, 1));
    box.subs[0] = (KlySubmesh){ 0, box.ni, 2 };
    box.nsub = 1;
    KlyHlodSource src[2] = { { mesh_view(&g), at(0, 0, 0) }, { mesh_view(&box), at(8, 3, 8) } };
    KlyHlodDesc d = { .sources = src, .source_count = 2, .target_ratio = 0.3f };
    /* material 0: a red/green checker texture; 1: plain blue, glowing (HDR); 2: transparent */
    uint8_t checker[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
        bool odd = ((i % 4) + (i / 4)) & 1;
        uint8_t px[4] = { odd ? 0 : 255, odd ? 255 : 0, 0, 255 };
        memcpy(&checker[i * 4], px, 4);
    }
    KlyHlodAtlasMaterial mats[3] = {
        { .desc = { .base_color = { 1, 1, 1, 1 }, .roughness = 0.5f, .metallic = 0 }, .base = { 4, 4, checker } },
        { .desc = { .base_color = { 0, 0, 1, 1 }, .roughness = 0.8f, .metallic = 1, .emissive = { 0, 3, 6 } } },
        { .desc = { .base_color = { 1, 1, 1, 0.5f }, .flags = KLY_RENDER_MATERIAL_ALPHA_BLEND } },
    };
    KlyHlodMesh a, b;
    KlyHlodAtlas aa, ab;
    KLY_REQUIRE(kly_hlod_bake(&d, &a));
    KLY_REQUIRE(kly_hlod_bake(&d, &b));
    KLY_REQUIRE(kly_hlod_bake_atlas(&a, mats, 3, 256, &aa));
    KLY_REQUIRE(kly_hlod_bake_atlas(&b, mats, 3, 256, &ab));
    KLY_EXPECT_EQ_U64(kly_hlod_mesh_hash(&a), kly_hlod_mesh_hash(&b));
    KLY_EXPECT(memcmp(aa.base, ab.base, 256 * 256 * 4) == 0 && memcmp(aa.orm, ab.orm, 256 * 256 * 4) == 0);
    KLY_EXPECT_EQ_INT(aa.size, 256);
    KLY_EXPECT_EQ_INT(aa.mip_count, 9);
    KLY_REQUIRE(a.tangents != NULL);
    KLY_REQUIRE(a.submesh_count == 2); /* the atlas, and the transparent box baked into it, drawn blended */
    KLY_EXPECT(a.submeshes[0].material == 0 && a.submeshes[1].material == 1);
    KLY_EXPECT_EQ_INT(aa.kept, 0);
    KLY_EXPECT(aa.blended > 0 && aa.blended * 3 == a.submeshes[1].index_count);
    /* the transparent box's texels keep its opacity; its UVs are in the atlas */
    {
        const uint32_t *ix = &a.indices[a.submeshes[1].first_index];
        KlyVec2 uv = kly_v2((a.uvs[ix[0]].x + a.uvs[ix[1]].x + a.uvs[ix[2]].x) / 3, (a.uvs[ix[0]].y + a.uvs[ix[1]].y + a.uvs[ix[2]].y) / 3);
        const uint8_t *px = &aa.base[((int)(uv.y * 256) * 256 + (int)(uv.x * 256)) * 4];
        KLY_EXPECT(px[3] > 110 && px[3] < 145);
    }
    /* emission baked, normalised by its largest value (6) */
    KLY_REQUIRE(aa.emissive != NULL);
    KLY_EXPECT_NEAR(aa.emissive_scale, 6, 1e-4);
    fprintf(stderr, "    atlas: %u triangles, %.1f texels/m\n", a.index_count / 3, (double)aa.density);
    /* every atlas triangle's centre texel shows its source material */
    uint32_t checked = 0, wrong = 0;
    for (uint32_t t = 0; t < a.submeshes[0].index_count / 3; t++) {
        const uint32_t *ix = &a.indices[t * 3];
        KlyVec2 uv = kly_v2(0, 0);
        KlyVec3 p = kly_v3(0, 0, 0);
        for (int k = 0; k < 3; k++) {
            KLY_EXPECT(a.uvs[ix[k]].x >= 0 && a.uvs[ix[k]].x <= 1 && a.uvs[ix[k]].y >= 0 && a.uvs[ix[k]].y <= 1);
            uv = kly_v2(uv.x + a.uvs[ix[k]].x / 3.0f, uv.y + a.uvs[ix[k]].y / 3.0f);
            p = kly_v3_add(p, kly_v3_scale(a.positions[ix[k]], 1.0f / 3.0f));
        }
        int x = (int)(uv.x * 256), y = (int)(uv.y * 256);
        const uint8_t *px = &aa.base[(y * 256 + x) * 4], *orm = &aa.orm[(y * 256 + x) * 4];
        bool left = p.x < 7.5f, right = p.x > 8.5f;
        if (!left && !right) continue; /* near the material border */
        checked++;
        /* the checker, bilinear: red and green in some mix, no blue */
        if (left && !(px[2] < 40 && px[0] + px[1] > 200 && orm[1] > 110 && orm[1] < 145)) wrong++;
        if (right && !(px[2] > 200 && px[0] < 40 && px[1] < 40 && orm[2] > 240)) wrong++;
        const uint8_t *em = &aa.emissive[(y * 256 + x) * 4];
        if (left && (em[0] > 5 || em[1] > 5 || em[2] > 5)) wrong++;
        if (right && !(em[0] < 5 && abs((int)em[1] - 128) < 8 && em[2] > 245)) wrong++;
    }
    fprintf(stderr, "    atlas: %u triangle centres checked, %u wrong\n", checked, wrong);
    KLY_EXPECT(checked > 20);
    KLY_EXPECT(wrong <= checked / 50);
    /* no texture means a flat normal */
    KLY_EXPECT(aa.normal[2] > 200);
    kly_hlod_atlas_free(&aa);
    kly_hlod_atlas_free(&ab);
    kly_hlod_mesh_free(&a);
    kly_hlod_mesh_free(&b);
    mesh_free(&g);
    mesh_free(&box);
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
    float px = kly_hlod_projected_error(1.0f, 10.0f, fov, 1080);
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
    /* A double-sided material shows its back faces: no cone test. */
    KlyMaterialDesc two = { .base_color = { 1, 1, 1, 1 }, .flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED };
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &quad, .mesh_count = 1, .instances = &qin, .instance_count = 1,
                                                  .materials = &two, .material_count = 1 }, &b));
    v.flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE;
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

/* ---- GPU ------------------------------------------------------------------------------ */

static KlyRhi *gpu(void) {
    static bool noted;
    KlyRhi *rhi = kly_rhi_create(&(KlyRhiDesc){ .app_name = "test_render", .validation = KLY_RHI_VALIDATION_ON });
    if (!noted) {
        fprintf(stderr, "    note: %s\n", rhi ? "render GPU tests on a Vulkan device" : "no Vulkan device, render GPU tests skipped");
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

typedef struct CopyTex { KlyRgTexture src; KlyRgBuffer dst; } CopyTex;
typedef struct CopyBuf { KlyRgBuffer src, dst; uint64_t size; } CopyBuf;

static void exec_copy_tex(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyTex *d = data;
    kly_cmd_copy_texture_to_buffer(cmd, kly_rg_get_texture(ctx, d->src), 0, 0, kly_rg_get_buffer(ctx, d->dst), 0);
}

static void exec_copy_buf(KlyCmd *cmd, const KlyRgContext *ctx, const void *data) {
    const CopyBuf *d = data;
    kly_cmd_copy_buffer(cmd, kly_rg_get_buffer(ctx, d->src), 0, kly_rg_get_buffer(ctx, d->dst), 0, d->size);
}

/* Copies a graph texture / buffer into a host-visible buffer (the pass is
 * kept because it writes an import). */
static void readback_tex(KlyRenderGraph *g, KlyRgTexture t, KlyBuffer dst) {
    CopyTex d = { t, kly_rg_import_buffer(g, "readback", dst, 0, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ) };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_tex, &d, sizeof d);
    kly_rg_use_texture(g, p, t, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

static void readback_buf(KlyRenderGraph *g, KlyRgBuffer b, KlyBuffer dst, uint64_t size) {
    CopyBuf d = { b, kly_rg_import_buffer(g, "readback", dst, size, KLY_RHI_ACCESS_HOST_READ, KLY_RHI_ACCESS_HOST_READ), size };
    KlyRgPass p = kly_rg_add_pass(g, "readback", KLY_QUEUE_GRAPHICS, exec_copy_buf, &d, sizeof d);
    kly_rg_use_buffer(g, p, b, KLY_RHI_ACCESS_TRANSFER_READ);
    kly_rg_use_buffer(g, p, d.dst, KLY_RHI_ACCESS_TRANSFER_WRITE);
}

static KlyBuffer host_buffer(KlyRhi *rhi, uint64_t size) {
    return kly_rhi_buffer_create(rhi, &(KlyBufferDesc){ .size = size, .memory = KLY_MEMORY_READBACK, .name = "host" });
}

static void run_graph(KlyRhi *rhi, KlyRenderGraph *g) {
    KlySyncPoint sp = kly_rg_execute(g);
    kly_rhi_frame_end(rhi);
    kly_rhi_sync_wait(rhi, sp);
}

/* A field of instanced boxes plus a merged grid, spread around the camera. */
typedef struct Field {
    TestMesh box, grid;
    KlyCookMesh meshes[2];
    KlyCookInstance inst[1 + 15 * 15];
    uint32_t n;
    KlyMaterialDesc mats[2];
    KlyZoneBatch batch;
} Field;

static void field_init(Field *f) {
    memset(f, 0, sizeof *f);
    f->box = make_box(kly_v3(0.6f, 0.6f, 0.6f));
    f->grid = make_grid(24, 60, 0.3f);
    f->meshes[0] = (KlyCookMesh){ 1, mesh_view(&f->box) };
    f->meshes[1] = (KlyCookMesh){ 2, mesh_view(&f->grid) };
    f->inst[f->n++] = (KlyCookInstance){ 1, at(-30, -2, -30), 9000 };
    for (int z = 0; z < 15; z++) {
        for (int x = 0; x < 15; x++) {
            KlyMat4 m = kly_mat4_trs(kly_v3((float)x * 4.1f - 29.3f, (float)((x * 7 + z * 3) % 5) - 1.3f, (float)z * 4.1f - 29.7f),
                                     kly_quat_axis_angle(kly_v3(0.3f, 1, 0.1f), (float)(x * z) * 0.37f), kly_v3(1, 1, 1));
            f->inst[f->n++] = (KlyCookInstance){ 0, m, 100 + (uint64_t)(z * 15 + x) };
        }
    }
    f->mats[0] = (KlyMaterialDesc){ .base_color = { 0.9f, 0.2f, 0.1f, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    f->mats[1] = (KlyMaterialDesc){ .base_color = { 0.1f, 0.7f, 0.2f, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KLY_CHECK(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = f->meshes, .mesh_count = 2, .instances = f->inst,
                                                .instance_count = f->n, .materials = f->mats, .material_count = 2 }, &f->batch));
}

static void field_free(Field *f) {
    kly_zone_batch_free(&f->batch);
    mesh_free(&f->box);
    mesh_free(&f->grid);
}

/* Whether the GPU emitted a command for (first_index, instance) in a group. */
static bool gpu_has(const KlyDrawIndexedIndirect *cmds, const uint32_t *counts, const KlyDrawGroup *g, uint32_t gi,
                    uint32_t first_index, uint32_t instance) {
    for (uint32_t k = 0; k < counts[gi]; k++) {
        const KlyDrawIndexedIndirect *c = &cmds[g->first_item + k];
        if (c->first_index == first_index && c->first_instance == instance) return true;
    }
    return false;
}

KLY_TEST(render_gpu_cull_matches_cpu_reference) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    Field f;
    field_init(&f);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &f.batch, f.mats, 2);
    const KlyZoneBatch *b = &f.batch;
    KlyBuffer hc = host_buffer(rhi, (uint64_t)b->item_count * sizeof(KlyDrawIndexedIndirect));
    KlyBuffer hn = host_buffer(rhi, (uint64_t)b->group_count * 4);
    KlyMat4 proj = kly_mat4_perspective(70 * KLY_DEG2RAD, 16.0f / 9.0f, 0.1f, 200.0f);
    /* Two cameras, each with the zone offset by the camera position
     * (camera-relative, as the renderer uses it). */
    KlyVec3 eyes[2] = { { 0, 3, 0 }, { 25, 10, 25 } };
    KlyVec3 targets[2] = { { 10, 0, -20 }, { 0, 0, 0 } };
    for (int cam = 0; cam < 2; cam++) {
        KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(targets[cam], eyes[cam]), kly_v3(0, 1, 0));
        KlyCullView cv = { .view_proj = kly_mat4_mul(proj, view), .zone_offset = kly_v3_neg(eyes[cam]),
                           .flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE };
        kly_rhi_frame_begin(rhi);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, (KlyRgTexture){ 0 });
        readback_buf(g, co.commands, hc, kly_rhi_buffer_size(rhi, hc));
        readback_buf(g, co.counts, hn, kly_rhi_buffer_size(rhi, hn));
        run_graph(rhi, g);
        kly_rg_destroy(g);
        const KlyDrawIndexedIndirect *cmds = kly_rhi_buffer_map(rhi, hc);
        const uint32_t *counts = kly_rhi_buffer_map(rhi, hn);
        uint32_t cpu_visible = 0, gpu_visible = 0, mismatches = 0;
        for (uint32_t gi = 0; gi < b->group_count; gi++) {
            const KlyDrawGroup *grp = &b->groups[gi];
            gpu_visible += counts[gi];
            KLY_EXPECT(counts[gi] <= grp->item_count);
            for (uint32_t i = grp->first_item; i < grp->first_item + grp->item_count; i++) {
                float margin;
                bool cpu = kly_cull_item_cpu(b, &cv, NULL, i, &margin);
                cpu_visible += cpu;
                const KlyGpuCluster *cl = &b->clusters[b->items[i].cluster];
                bool gpu_vis = gpu_has(cmds, counts, grp, gi, cl->first_index, b->items[i].instance);
                if (cpu != gpu_vis && fabsf(margin) > 1e-3f) mismatches++;
            }
        }
        KLY_EXPECT_EQ_INT(mismatches, 0);
        KLY_EXPECT(cpu_visible > 10 && cpu_visible < b->item_count); /* the test actually culls */
        KLY_EXPECT(abs((int)gpu_visible - (int)cpu_visible) <= 2);
    }
    kly_rhi_buffer_destroy(rhi, hc);
    kly_rhi_buffer_destroy(rhi, hn);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    field_free(&f);
    gpu_done(rhi);
}

/* Culled commands come in item order within each group, the same bytes on
 * every run: an append in thread completion order would change the draw
 * order from frame to frame (depth ties, blending). */
KLY_TEST(render_gpu_cull_commands_in_item_order) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    Field f;
    field_init(&f);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &f.batch, f.mats, 2);
    const KlyZoneBatch *b = &f.batch;
    uint64_t csize = (uint64_t)b->item_count * sizeof(KlyDrawIndexedIndirect), nsize = (uint64_t)b->group_count * 4;
    KlyBuffer hc = host_buffer(rhi, csize), hn = host_buffer(rhi, nsize);
    KlyDrawIndexedIndirect *first = kly_alloc(csize);
    uint32_t *first_n = kly_alloc(nsize);
    KlyMat4 proj = kly_mat4_perspective(70 * KLY_DEG2RAD, 16.0f / 9.0f, 0.1f, 200.0f);
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(10, -3, -20), kly_v3(0, 1, 0));
    KlyCullView cv = { .view_proj = kly_mat4_mul(proj, view), .zone_offset = kly_v3(0, -3, 0),
                       .flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE };
    uint32_t differ = 0, out_of_order = 0, drawn = 0;
    for (int run = 0; run < 12; run++) {
        kly_rhi_frame_begin(rhi);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, (KlyRgTexture){ 0 });
        readback_buf(g, co.commands, hc, csize);
        readback_buf(g, co.counts, hn, nsize);
        run_graph(rhi, g);
        kly_rg_destroy(g);
        const KlyDrawIndexedIndirect *cmds = kly_rhi_buffer_map(rhi, hc);
        const uint32_t *counts = kly_rhi_buffer_map(rhi, hn);
        if (!run) {
            memcpy(first, cmds, csize);
            memcpy(first_n, counts, nsize);
            for (uint32_t gi = 0; gi < b->group_count; gi++) {
                const KlyDrawGroup *grp = &b->groups[gi];
                drawn += counts[gi];
                int64_t last = -1;
                for (uint32_t k = 0; k < counts[gi]; k++) {
                    const KlyDrawIndexedIndirect *c = &cmds[grp->first_item + k];
                    int64_t at = -1;
                    for (uint32_t i = grp->first_item; i < grp->first_item + grp->item_count && at < 0; i++)
                        if (b->clusters[b->items[i].cluster].first_index == c->first_index && b->items[i].instance == c->first_instance)
                            at = i;
                    out_of_order += at <= last;
                    last = at;
                }
            }
            continue;
        }
        differ += memcmp(first_n, counts, nsize) != 0;
        for (uint32_t gi = 0; gi < b->group_count; gi++) {
            const KlyDrawGroup *grp = &b->groups[gi];
            if (first_n[gi] == counts[gi] &&
                memcmp(&first[grp->first_item], &cmds[grp->first_item], counts[gi] * sizeof(KlyDrawIndexedIndirect)) != 0)
                differ++;
        }
    }
    if (differ || out_of_order) fprintf(stderr, "    %u of %u commands out of item order, %u runs differ\n", out_of_order, drawn, differ);
    KLY_EXPECT(drawn > 20);
    KLY_EXPECT_EQ_INT(out_of_order, 0);
    KLY_EXPECT_EQ_INT(differ, 0);
    kly_free(first);
    kly_free(first_n);
    kly_rhi_buffer_destroy(rhi, hc);
    kly_rhi_buffer_destroy(rhi, hn);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    field_free(&f);
    gpu_done(rhi);
}

/* A group of thousands of clusters is packed chunk by chunk in parallel
 * (shaders/cull.slang): its drawn commands still come in item order, as
 * many as the CPU reference finds, in every chunk, the same every run. */
KLY_TEST(render_gpu_cull_packs_large_groups_in_order) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { N = 40 }; /* 1600 boxes: one instanced group of 1600 items, seven chunks */
    TestMesh box = make_box(kly_v3(0.3f, 0.3f, 0.3f));
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyCookInstance *inst = KLY_NEW_ARRAY(KlyCookInstance, N * N);
    for (int z = 0; z < N; z++)
        for (int x = 0; x < N; x++) inst[z * N + x] = (KlyCookInstance){ 0, at((float)x - 20, 0, (float)z - 45), 10 + (uint64_t)(z * N + x) };
    KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = inst, .instance_count = N * N,
                                                  .materials = &mat, .material_count = 1, .instancing_threshold = 1 }, &b));
    uint32_t big = 0;
    for (uint32_t gi = 0; gi < b.group_count; gi++) big = KLY_MAX(big, b.groups[gi].item_count);
    KLY_REQUIRE(big > 4 * 256);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, &mat, 1);
    uint64_t csize = (uint64_t)b.item_count * sizeof(KlyDrawIndexedIndirect), nsize = (uint64_t)b.group_count * 4;
    KlyBuffer hc = host_buffer(rhi, csize), hn = host_buffer(rhi, nsize);
    KlyMat4 proj = kly_mat4_perspective(50 * KLY_DEG2RAD, 1.0f, 0.1f, 200.0f);
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0.35f, -0.4f, -1), kly_v3(0, 1, 0));
    KlyCullView cv = { .view_proj = kly_mat4_mul(proj, view), .zone_offset = kly_v3(0, -6, 0), .flags = KLY_CULL_FRUSTUM };
    KlyDrawIndexedIndirect *first = kly_alloc(csize);
    uint32_t *first_n = kly_alloc(nsize);
    uint32_t differ = 0;
    for (int run = 0; run < 4; run++) {
        kly_rhi_frame_begin(rhi);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, (KlyRgTexture){ 0 });
        readback_buf(g, co.commands, hc, csize);
        readback_buf(g, co.counts, hn, nsize);
        run_graph(rhi, g);
        kly_rg_destroy(g);
        const KlyDrawIndexedIndirect *cmds = kly_rhi_buffer_map(rhi, hc);
        const uint32_t *counts = kly_rhi_buffer_map(rhi, hn);
        if (run) {
            differ += memcmp(first_n, counts, nsize) != 0;
            for (uint32_t gi = 0; gi < b.group_count; gi++)
                differ += memcmp(&first[b.groups[gi].first_item], &cmds[b.groups[gi].first_item],
                                 KLY_MIN(counts[gi], first_n[gi]) * sizeof(KlyDrawIndexedIndirect)) != 0;
            continue;
        }
        memcpy(first, cmds, csize);
        memcpy(first_n, counts, nsize);
        uint32_t cpu_visible = 0, gpu_visible = 0, out_of_order = 0, chunks_drawn = 0;
        for (uint32_t gi = 0; gi < b.group_count; gi++) {
            const KlyDrawGroup *grp = &b.groups[gi];
            gpu_visible += counts[gi];
            KLY_EXPECT(counts[gi] <= grp->item_count);
            bool chunk_seen[16] = { false };
            int64_t last = -1;
            for (uint32_t k = 0; k < counts[gi]; k++) {
                const KlyDrawIndexedIndirect *c = &cmds[grp->first_item + k];
                int64_t at_item = -1;
                for (uint32_t i = grp->first_item; i < grp->first_item + grp->item_count && at_item < 0; i++)
                    if (b.clusters[b.items[i].cluster].first_index == c->first_index && b.items[i].instance == c->first_instance)
                        at_item = i;
                out_of_order += at_item <= last;
                last = at_item;
                uint32_t ch = at_item >= 0 ? (uint32_t)(at_item - grp->first_item) / 256u : 0;
                if (ch < 16) chunk_seen[ch] = true;
            }
            for (int ch = 0; ch < 16; ch++) chunks_drawn += chunk_seen[ch];
            for (uint32_t i = grp->first_item; i < grp->first_item + grp->item_count; i++) cpu_visible += kly_cull_item_cpu(&b, &cv, NULL, i, NULL);
        }
        fprintf(stderr, "    large group: %u items, %u drawn (cpu %u), %u chunks with drawn commands, %u out of order\n", big,
                gpu_visible, cpu_visible, chunks_drawn, out_of_order);
        KLY_EXPECT_EQ_INT(out_of_order, 0);
        KLY_EXPECT(cpu_visible > 300 && cpu_visible < b.item_count);
        KLY_EXPECT(abs((int)gpu_visible - (int)cpu_visible) <= 4);
        KLY_EXPECT(chunks_drawn >= 3);
    }
    KLY_EXPECT_EQ_INT(differ, 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(rhi), 0);
    kly_free(first);
    kly_free(first_n);
    kly_free(inst);
    kly_rhi_buffer_destroy(rhi, hc);
    kly_rhi_buffer_destroy(rhi, hn);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&b);
    mesh_free(&box);
    gpu_done(rhi);
}

/* Back-face cone culling on the GPU follows the group's double-sided bit,
 * also after a live material change re-keyed the zone's groups. */
KLY_TEST(render_gpu_cone_cull_respects_double_sided_live) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyVec3 qp[4] = { { -1, -1, 0 }, { 1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 } };
    KlyVec3 qn[4] = { { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 }, { 0, 0, -1 } };
    uint32_t qi[6] = { 0, 2, 1, 0, 3, 2 };
    KlyCookMesh quad = { 2, { .positions = qp, .normals = qn, .vertex_count = 4, .indices = qi, .index_count = 6 } };
    KlyCookInstance qin = { 0, at(0, 0, -5), 7 };
    KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &quad, .mesh_count = 1, .instances = &qin, .instance_count = 1,
                                                  .materials = &mat, .material_count = 1 }, &b));
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, &mat, 1);
    KlyBuffer hn = host_buffer(rhi, 16);
    KlyCullView cv = { .view_proj = kly_mat4_perspective(60 * KLY_DEG2RAD, 1, 0.1f, 100), .flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE };
    uint32_t drawn[2];
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) {
            mat.flags = KLY_RENDER_MATERIAL_DOUBLE_SIDED;
            KLY_REQUIRE(kly_renderer_zone_update_materials(z, &mat, 1));
        }
        kly_rhi_frame_begin(rhi);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, (KlyRgTexture){ 0 });
        readback_buf(g, co.counts, hn, 4);
        run_graph(rhi, g);
        kly_rg_destroy(g);
        drawn[pass] = *(const uint32_t *)kly_rhi_buffer_map(rhi, hn);
    }
    KLY_EXPECT_EQ_INT(drawn[0], 0); /* single-sided, seen from behind: culled */
    KLY_EXPECT_EQ_INT(drawn[1], 1); /* double-sided now: drawn */
    kly_rhi_buffer_destroy(rhi, hn);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&b);
    gpu_done(rhi);
}

/* A material's parameter block holds texture references; replacing the
 * block releases those it held (once nothing else uses them). */
KLY_TEST(render_zone_material_textures_released_with_block) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    uint8_t px[4 * 4 * 4];
    memset(px, 200, sizeof px);
    KlyTextureMip mip = { px, sizeof px };
    KlyRenderTextureDesc td = { .format = KLY_FORMAT_RGBA8_UNORM, .width = 4, .height = 4, .mip_count = 1, .mips = &mip };
    TestMesh grid = make_grid(2, 1, 0);
    KlyCookMesh cm = { 1, mesh_view(&grid) };
    KlyCookInstance in = { 0, kly_mat4_identity(), 1 };
    KlyMaterialDesc mats[2] = { { .base_color = { 1, 1, 1, 1 } }, { .base_color = { 1, 1, 1, 1 } } };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &in, .instance_count = 1,
                                                  .materials = mats, .material_count = 2 }, &b));
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, mats, 2);
    const uint64_t a = 0xa, c = 0xc, shared = 0x5;
    kly_renderer_texture_acquire(r, a, &td);
    kly_renderer_texture_acquire(r, shared, &td);
    kly_renderer_zone_adopt_material_textures(z, 1, (uint64_t[]){ a, shared }, 2);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 2);
    /* the new block samples c and the shared one */
    kly_renderer_texture_acquire(r, c, &td);
    kly_renderer_texture_acquire(r, shared, NULL);
    kly_renderer_zone_adopt_material_textures(z, 1, (uint64_t[]){ c, shared }, 2);
    KLY_EXPECT(kly_renderer_texture_find(r, a) == KLY_BINDLESS_NONE); /* released with its block */
    KLY_EXPECT(kly_renderer_texture_find(r, shared) != KLY_BINDLESS_NONE);
    KLY_EXPECT(kly_renderer_texture_find(r, c) != KLY_BINDLESS_NONE);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 2);
    kly_renderer_zone_destroy(r, z);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 0);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&b);
    mesh_free(&grid);
    gpu_done(rhi);
}

/* Mesh LODs: an instanced mesh gets simplified levels; culling keeps one
 * level per instance (finer near, coarser far, coarser still with a
 * positive bias), the same on the GPU as on the CPU. */
KLY_TEST(render_mesh_lods_selected_by_screen_error) {
    TestMesh grid = make_grid(24, 8, 0.8f);
    KlyCookMesh mesh = { 7, mesh_view(&grid) };
    enum { N = 8 };
    KlyCookInstance inst[N];
    for (int i = 0; i < N; i++) inst[i] = (KlyCookInstance){ 0, at(-4, -1, -10.0f - (float)i * (float)(i + 1) * 12.0f), 50 + (uint64_t)i };
    KlyMaterialDesc mats[2] = { { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE },
                                { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE } };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &mesh, .mesh_count = 1, .instances = inst, .instance_count = N,
                                                  .materials = mats, .material_count = 2, .lod_levels = 4 }, &b));
    KLY_REQUIRE(b.item_lods != NULL);
    KLY_EXPECT_EQ_INT(b.lod_group_count, 1);
    KLY_EXPECT(b.lod_groups[0].levels >= 3);
    for (uint32_t l = 1; l + 1 < b.lod_groups[0].levels; l++) KLY_EXPECT(b.lod_groups[0].error[l] >= b.lod_groups[0].error[l - 1]);
    /* without LODs the same cook has only level 0 (and the old layout) */
    KlyZoneBatch plain;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &mesh, .mesh_count = 1, .instances = inst, .instance_count = N,
                                                  .materials = mats, .material_count = 2 }, &plain));
    KLY_EXPECT(plain.item_lods == NULL && b.item_count > plain.item_count);
    KLY_EXPECT_EQ_INT(b.draw_count, plain.draw_count); /* static draws: level 0 */
    KlyMat4 proj = kly_mat4_perspective(60 * KLY_DEG2RAD, 16.0f / 9.0f, 0.1f, 2000.0f);
    KlyCullView cv = { .view_proj = kly_mat4_mul(proj, kly_mat4_identity()), .flags = KLY_CULL_FRUSTUM,
                       .lod_scale = kly_render_lod_scale(proj, 720, 0) };
    uint32_t level_of[N], coarse_of[N];
    for (int i = 0; i < N; i++) level_of[i] = coarse_of[i] = UINT32_MAX;
    KlyCullView biased = cv;
    biased.lod_scale = kly_render_lod_scale(proj, 720, 2.0f);
    for (uint32_t i = 0; i < b.item_count; i++) {
        uint32_t in = b.items[i].instance, lvl = b.item_lods[i] & 3;
        if (kly_cull_item_cpu(&b, &cv, NULL, i, NULL)) {
            KLY_EXPECT(level_of[in] == UINT32_MAX || level_of[in] == lvl); /* one level per instance */
            level_of[in] = lvl;
        }
        if (kly_cull_item_cpu(&b, &biased, NULL, i, NULL)) coarse_of[in] = lvl;
    }
    fprintf(stderr, "    lods: %u levels, levels by distance:", b.lod_groups[0].levels);
    for (int i = 0; i < N; i++) fprintf(stderr, " %u", level_of[i]);
    fprintf(stderr, " (bias +2:");
    for (int i = 0; i < N; i++) fprintf(stderr, " %u", coarse_of[i]);
    fprintf(stderr, ")\n");
    KLY_EXPECT_EQ_INT(level_of[0], 0);
    KLY_EXPECT(level_of[N - 1] > 0 && level_of[N - 1] != UINT32_MAX);
    for (int i = 1; i < N; i++) KLY_EXPECT(level_of[i] >= level_of[i - 1]);
    for (int i = 0; i < N; i++) KLY_EXPECT(coarse_of[i] >= level_of[i]);
    KlyCullView lod0 = cv;
    lod0.lod_scale = 0; /* no selection: level 0 everywhere */
    for (uint32_t i = 0; i < b.item_count; i++)
        if ((b.item_lods[i] & 3) != 0) KLY_EXPECT(!kly_cull_item_cpu(&b, &lod0, NULL, i, NULL));
    /* the batch blob keeps LODs through a reload */
    KlyZoneBatch view;
    void *copy = kly_alloc_aligned(b.blob_size, 16);
    memcpy(copy, b.blob, b.blob_size);
    KLY_REQUIRE(kly_zone_batch_load(copy, b.blob_size, &view));
    KLY_EXPECT(view.item_lods && view.lod_group_count == 1 && kly_zone_batch_hash(&view) == kly_zone_batch_hash(&b));

    KlyRhi *rhi = gpu();
    if (rhi) {
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        KLY_REQUIRE(r != NULL);
        KlyRenderZone *z = kly_renderer_zone_create(r, &b, mats, 2);
        KlyBuffer hc = host_buffer(rhi, (uint64_t)b.item_count * sizeof(KlyDrawIndexedIndirect));
        KlyBuffer hn = host_buffer(rhi, (uint64_t)b.group_count * 4);
        kly_rhi_frame_begin(rhi);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, (KlyRgTexture){ 0 });
        readback_buf(g, co.commands, hc, kly_rhi_buffer_size(rhi, hc));
        readback_buf(g, co.counts, hn, kly_rhi_buffer_size(rhi, hn));
        run_graph(rhi, g);
        kly_rg_destroy(g);
        const KlyDrawIndexedIndirect *cmds = kly_rhi_buffer_map(rhi, hc);
        const uint32_t *counts = kly_rhi_buffer_map(rhi, hn);
        uint32_t mismatches = 0, drawn = 0;
        for (uint32_t gi = 0; gi < b.group_count; gi++) {
            const KlyDrawGroup *grp = &b.groups[gi];
            drawn += counts[gi];
            for (uint32_t i = grp->first_item; i < grp->first_item + grp->item_count; i++) {
                const KlyGpuCluster *cl = &b.clusters[b.items[i].cluster];
                bool cpu = kly_cull_item_cpu(&b, &cv, NULL, i, NULL);
                if (cpu != gpu_has(cmds, counts, grp, gi, cl->first_index, b.items[i].instance)) mismatches++;
            }
        }
        KLY_EXPECT_EQ_INT(mismatches, 0);
        KLY_EXPECT(drawn > 0);
        kly_rhi_buffer_destroy(rhi, hc);
        kly_rhi_buffer_destroy(rhi, hn);
        kly_renderer_zone_destroy(r, z);
        kly_renderer_destroy(r);
        gpu_done(rhi);
    }
    kly_zone_batch_free(&view);
    kly_free_aligned(copy);
    kly_zone_batch_free(&plain);
    kly_zone_batch_free(&b);
    mesh_free(&grid);
}

/* Mesh LODs of merged (single-use) geometry: each merged source large
 * enough gets a chain of its own in zone space; one level per source is
 * drawn (finer near, coarser far), static draws stay level 0, and the GPU
 * selects exactly what the CPU reference does. */
KLY_TEST(render_mesh_lods_cover_merged_geometry) {
    TestMesh grid = make_grid(24, 8, 0.8f), small = make_grid(4, 2, 0.1f);
    grid.subs[0] = (KlySubmesh){ 0, grid.ni, 0 }; /* one material: one source per instance */
    grid.nsub = 1;
    enum { N = 6 };
    KlyCookMesh meshes[N + 1];
    KlyCookInstance inst[N + 1];
    for (int i = 0; i < N; i++) {
        meshes[i] = (KlyCookMesh){ 100 + (uint64_t)i, mesh_view(&grid) }; /* distinct ids: each used once, merged */
        inst[i] = (KlyCookInstance){ (uint32_t)i, at(-4, -1, -10.0f - (float)i * (float)(i + 1) * 14.0f), 70 + (uint64_t)i };
    }
    meshes[N] = (KlyCookMesh){ 200, mesh_view(&small) }; /* below lod_min_triangles: no chain */
    inst[N] = (KlyCookInstance){ N, at(0, -1, -5), 99 };
    KlyMaterialDesc mats[2] = { { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE },
                                { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE } };
    KlyZoneCookDesc desc = { .meshes = meshes, .mesh_count = N + 1, .instances = inst, .instance_count = N + 1,
                             .materials = mats, .material_count = 2, .lod_levels = 4 };
    KlyZoneBatch b, b2, plain;
    KLY_REQUIRE(kly_zone_cook(&desc, &b));
    KLY_REQUIRE(kly_zone_cook(&desc, &b2));
    KLY_EXPECT_EQ_U64(kly_zone_batch_hash(&b), kly_zone_batch_hash(&b2)); /* deterministic */
    desc.lod_levels = 0;
    KLY_REQUIRE(kly_zone_cook(&desc, &plain));
    KLY_EXPECT_EQ_INT(b.merged_mesh_count, N + 1);
    KLY_EXPECT_EQ_INT(b.instanced_mesh_count, 0);
    KLY_REQUIRE(b.item_lods != NULL);
    KLY_EXPECT_EQ_INT(b.lod_group_count, N);
    for (uint32_t gi = 0; gi < b.lod_group_count; gi++) KLY_EXPECT(b.lod_groups[gi].levels >= 3);
    KLY_EXPECT(plain.item_lods == NULL && b.item_count > plain.item_count);
    /* the static draws are level 0: as many indices as without LODs */
    uint32_t drawn_b = 0, drawn_p = 0;
    for (uint32_t i = 0; i < b.draw_count; i++) drawn_b += b.draws[i].index_count;
    for (uint32_t i = 0; i < plain.draw_count; i++) drawn_p += plain.draws[i].index_count;
    KLY_EXPECT_EQ_INT(b.draw_count, plain.draw_count);
    KLY_EXPECT_EQ_INT(drawn_b, drawn_p);
    KlyMat4 proj = kly_mat4_perspective(60 * KLY_DEG2RAD, 16.0f / 9.0f, 0.1f, 2000.0f);
    KlyCullView cv = { .view_proj = proj, .flags = KLY_CULL_FRUSTUM, .lod_scale = kly_render_lod_scale(proj, 720, 0) };
    /* level per source (lod group), from the items culling keeps */
    uint32_t level_of[N];
    for (int i = 0; i < N; i++) level_of[i] = UINT32_MAX;
    uint32_t tris_lod = 0, tris_plain = 0;
    for (uint32_t i = 0; i < b.item_count; i++) {
        if (!kly_cull_item_cpu(&b, &cv, NULL, i, NULL)) continue;
        tris_lod += b.clusters[b.items[i].cluster].index_count / 3;
        uint32_t w = b.item_lods[i];
        if (w == KLY_ITEM_NO_LOD) continue;
        uint32_t grp = w >> 2;
        KLY_EXPECT(level_of[grp] == UINT32_MAX || level_of[grp] == (w & 3));
        level_of[grp] = w & 3;
    }
    for (uint32_t i = 0; i < plain.item_count; i++)
        if (kly_cull_item_cpu(&plain, &cv, NULL, i, NULL)) tris_plain += plain.clusters[plain.items[i].cluster].index_count / 3;
    fprintf(stderr, "    merged lods: levels by distance");
    for (int i = 0; i < N; i++) fprintf(stderr, " %u", level_of[i]);
    fprintf(stderr, ", %u of %u triangles drawn\n", tris_lod, tris_plain);
    KLY_EXPECT_EQ_INT(level_of[0], 0);
    KLY_EXPECT(level_of[N - 1] > 0 && level_of[N - 1] != UINT32_MAX);
    for (int i = 1; i < N; i++) KLY_EXPECT(level_of[i] >= level_of[i - 1]);
    KLY_EXPECT(tris_lod < tris_plain);
    /* entity picking still maps merged vertices back */
    KLY_EXPECT_EQ_U64(kly_zone_batch_pick(&b, b.items[0].instance, b.entity_ranges[0].first_vertex), b.entity_ranges[0].guid);

    KlyRhi *rhi = gpu();
    if (rhi) {
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        KLY_REQUIRE(r != NULL);
        KlyRenderZone *z = kly_renderer_zone_create(r, &b, mats, 2);
        KlyBuffer hc = host_buffer(rhi, (uint64_t)b.item_count * sizeof(KlyDrawIndexedIndirect));
        KlyBuffer hn = host_buffer(rhi, (uint64_t)b.group_count * 4);
        kly_rhi_frame_begin(rhi);
        KlyRenderGraph *g = kly_rg_create(rhi);
        KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, (KlyRgTexture){ 0 });
        readback_buf(g, co.commands, hc, kly_rhi_buffer_size(rhi, hc));
        readback_buf(g, co.counts, hn, kly_rhi_buffer_size(rhi, hn));
        run_graph(rhi, g);
        kly_rg_destroy(g);
        const KlyDrawIndexedIndirect *cmds = kly_rhi_buffer_map(rhi, hc);
        const uint32_t *counts = kly_rhi_buffer_map(rhi, hn);
        uint32_t mismatches = 0;
        for (uint32_t gi = 0; gi < b.group_count; gi++) {
            const KlyDrawGroup *grp = &b.groups[gi];
            for (uint32_t i = grp->first_item; i < grp->first_item + grp->item_count; i++) {
                const KlyGpuCluster *cl = &b.clusters[b.items[i].cluster];
                bool cpu = kly_cull_item_cpu(&b, &cv, NULL, i, NULL);
                if (cpu != gpu_has(cmds, counts, grp, gi, cl->first_index, b.items[i].instance)) mismatches++;
            }
        }
        KLY_EXPECT_EQ_INT(mismatches, 0);
        kly_rhi_buffer_destroy(rhi, hc);
        kly_rhi_buffer_destroy(rhi, hn);
        kly_renderer_zone_destroy(r, z);
        kly_renderer_destroy(r);
        gpu_done(rhi);
    }
    kly_zone_batch_free(&plain);
    kly_zone_batch_free(&b2);
    kly_zone_batch_free(&b);
    mesh_free(&small);
    mesh_free(&grid);
}

KLY_TEST(render_gpu_hiz_occlusion_matches_cpu) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 77, H = 40 };
    float *depth = KLY_NEW_ARRAY(float, W * H);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) depth[y * W + x] = x < W / 2 ? 0.2f : 1.0f; /* wall on the left */
    }
    KlyTexture dtex = kly_rhi_texture_create(rhi, &(KlyTextureDesc){ .format = KLY_FORMAT_D32_FLOAT, .width = W, .height = H,
        .usage = KLY_TEXTURE_SAMPLED | KLY_TEXTURE_DEPTH_TARGET | KLY_TEXTURE_TRANSFER_DST, .name = "depth" });
    KLY_REQUIRE(kly_rhi_upload_texture_now(rhi, dtex, 0, 0, depth, W * H * 4, KLY_RHI_ACCESS_SHADER_READ));
    KlyHizPyramid cpu;
    kly_hiz_build_cpu(depth, W, H, &cpu);

    TestMesh box = make_box(kly_v3(0.5f, 0.5f, 0.5f));
    KlyCookMesh cm = { 1, mesh_view(&box) };
    KlyCookInstance in[12];
    for (int i = 0; i < 12; i++)
        in[i] = (KlyCookInstance){ 0, at((float)(i % 6) * 2.4f - 6.0f, (float)(i / 6) * 2.0f - 1.0f, -25), (uint64_t)i + 1 };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = in, .instance_count = 12 }, &b));
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, NULL, 0);
    KlyCullView cv = { .view_proj = kly_mat4_mul(kly_mat4_perspective(1.0f, (float)W / H, 0.1f, 100.0f),
                                                 kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0))),
                       .flags = KLY_CULL_FRUSTUM | KLY_CULL_HIZ, .hiz_width = W, .hiz_height = H, .hiz_mips = cpu.mips };
    KlyBuffer hc = host_buffer(rhi, (uint64_t)b.item_count * sizeof(KlyDrawIndexedIndirect));
    KlyBuffer hn = host_buffer(rhi, 4);
    KlyBuffer hz = host_buffer(rhi, W * H * 4);
    kly_rhi_frame_begin(rhi);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyRgTexture d = kly_rg_import_texture(g, "depth", dtex, &(KlyRgTextureDesc){ .format = KLY_FORMAT_D32_FLOAT, .width = W, .height = H },
                                           KLY_RHI_ACCESS_SHADER_READ, KLY_RHI_ACCESS_SHADER_READ);
    KlyRgTexture hiz = kly_render_add_hiz(g, r, d);
    KlyCullOutputs co = kly_render_add_cull(g, r, z, &cv, hiz);
    readback_buf(g, co.commands, hc, kly_rhi_buffer_size(rhi, hc));
    readback_buf(g, co.counts, hn, 4);
    readback_tex(g, hiz, hz); /* mip 0 */
    run_graph(rhi, g);
    kly_rg_destroy(g);
    KLY_EXPECT(memcmp(kly_rhi_buffer_map(rhi, hz), cpu.levels[0], W * H * 4) == 0);
    const KlyDrawIndexedIndirect *cmds = kly_rhi_buffer_map(rhi, hc);
    const uint32_t *counts = kly_rhi_buffer_map(rhi, hn);
    uint32_t occluded = 0;
    for (uint32_t i = 0; i < b.item_count; i++) {
        bool c = kly_cull_item_cpu(&b, &cv, &cpu, i, NULL);
        bool gv = gpu_has(cmds, counts, &b.groups[0], 0, b.clusters[b.items[i].cluster].first_index, b.items[i].instance);
        KLY_EXPECT_EQ_INT(gv, c);
        occluded += !c;
    }
    KLY_EXPECT_EQ_INT(occluded, 6); /* the left boxes are behind the wall */
    kly_hiz_free(&cpu);
    kly_free(depth);
    kly_rhi_buffer_destroy(rhi, hc);
    kly_rhi_buffer_destroy(rhi, hn);
    kly_rhi_buffer_destroy(rhi, hz);
    kly_rhi_texture_destroy(rhi, dtex);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&b);
    mesh_free(&box);
    gpu_done(rhi);
}

typedef struct Rgba8 { uint8_t r, g, b, a; } Rgba8;

static bool near_rgb(Rgba8 p, float r, float g, float b, int tol) {
    int er = (int)lrintf(fminf(r, 1) * 255), eg = (int)lrintf(fminf(g, 1) * 255), eb = (int)lrintf(fminf(b, 1) * 255);
    bool ok = abs(p.r - er) <= tol && abs(p.g - eg) <= tol && abs(p.b - eb) <= tol;
    if (!ok) fprintf(stderr, "    pixel (%d,%d,%d) expected (%d,%d,%d)\n", p.r, p.g, p.b, er, eg, eb);
    return ok;
}

/* Floor slab (green) and two boxes (red), all merged into one zone. */
typedef struct Room {
    TestMesh box, slab;
    KlyCookMesh meshes[2];
    KlyCookInstance inst[3];
    KlyMaterialDesc mats[2];
    KlyZoneBatch batch;
} Room;

static void room_init(Room *rm) {
    memset(rm, 0, sizeof *rm);
    rm->box = make_box(kly_v3(1, 1, 1));
    rm->slab = make_box(kly_v3(20, 0.5f, 20));
    rm->slab.subs[0] = (KlySubmesh){ 0, 36, 1 };
    rm->slab.nsub = 1;
    rm->meshes[0] = (KlyCookMesh){ 1, mesh_view(&rm->box) };
    rm->meshes[1] = (KlyCookMesh){ 2, mesh_view(&rm->slab) };
    rm->inst[0] = (KlyCookInstance){ 1, at(0, -0.5f, 0), 1 };
    rm->inst[1] = (KlyCookInstance){ 0, at(0, 1, 0), 2 };
    rm->inst[2] = (KlyCookInstance){ 0, at(0, 1, -12), 3 }; /* far box, hidden behind the near one */
    rm->mats[0] = (KlyMaterialDesc){ .base_color = { 0.8f, 0.1f, 0.1f, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    rm->mats[1] = (KlyMaterialDesc){ .base_color = { 0.2f, 0.6f, 0.2f, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
    KLY_CHECK(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = rm->meshes, .mesh_count = 2, .instances = rm->inst,
                                                .instance_count = 3, .materials = rm->mats, .material_count = 2,
                                                .instancing_threshold = 3 }, &rm->batch));
}

static void room_free(Room *rm) {
    kly_zone_batch_free(&rm->batch);
    mesh_free(&rm->box);
    mesh_free(&rm->slab);
}

KLY_TEST(render_forward_draws_merged_zone) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 64 };
    Room rm;
    room_init(&rm);
    KLY_EXPECT_EQ_INT(rm.batch.instanced_mesh_count, 0); /* everything merged */
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KLY_REQUIRE(r != NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &rm.batch, rm.mats, 2);
    /* The camera is far from the world origin, in cell (1000, 0, 1000) of
     * 128 m cells, 6 m in front of the box; the zone offset keeps floats small. */
    KlyIVec3 cam_cell = kly_iv3(1000, 0, 1000);
    KlyVec3 offset = kly_render_zone_offset(cam_cell, cam_cell, kly_v3(0, 2, 6), kly_dv3(128, 64, 128));
    KlyViewZone vz = { z, offset };
    KlyVec3 sun = kly_v3_norm(kly_v3(0.3f, 1.0f, 0.6f));
    KlyRenderView view = {
        .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, -1, -6), kly_v3(0, 1, 0)),
        .proj = kly_mat4_perspective(60 * KLY_DEG2RAD, (float)W / H, 0.1f, 100.0f),
        .width = W, .height = H,
        .clear_color = { 0.1f, 0.2f, 0.4f, 1 },
        .sun_direction = sun, .sun_color = { 0.8f, 0.8f, 0.8f }, .ambient = { 0.2f, 0.2f, 0.2f },
        .zones = &vz, .zone_count = 1,
    };
    KlyBuffer px_buf[2] = { host_buffer(rhi, W * H * 4), host_buffer(rhi, W * H * 4) };
    KlyBuffer counts = host_buffer(rhi, rm.batch.group_count * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    for (int pass = 0; pass < 2; pass++) {
        view.cull_flags = pass ? (KLY_CULL_FRUSTUM | KLY_CULL_CONE) : 0;
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &view, "main");
        readback_tex(g, vo.color, px_buf[pass]);
        if (pass) readback_buf(g, vo.counts, counts, rm.batch.group_count * 4);
        run_graph(rhi, g);
    }
    const Rgba8 *a = kly_rhi_buffer_map(rhi, px_buf[0]), *c = kly_rhi_buffer_map(rhi, px_buf[1]);
    /* GPU-culled and unculled drawing give the same image. */
    KLY_EXPECT(memcmp(a, c, W * H * 4) == 0);
    /* Sky at the top, the box's front face (+Z) in the middle, floor (+Y) at the bottom. */
    KLY_EXPECT(near_rgb(a[2 * W + W / 2], 0.1f, 0.2f, 0.4f, 1));
    float lf = 0.2f + 0.8f * fmaxf(sun.z, 0), lt = 0.2f + 0.8f * sun.y;
    KLY_EXPECT(near_rgb(a[(H / 2) * W + W / 2], 0.8f * lf, 0.1f * lf, 0.1f * lf, 2));
    KLY_EXPECT(near_rgb(a[(H - 3) * W + W / 2], 0.2f * lt, 0.6f * lt, 0.2f * lt, 2));
    const uint32_t *n = kly_rhi_buffer_map(rhi, counts);
    uint32_t visible = 0;
    for (uint32_t gi = 0; gi < rm.batch.group_count; gi++) visible += n[gi];
    KLY_EXPECT(visible > 0 && visible <= rm.batch.item_count);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px_buf[0]);
    kly_rhi_buffer_destroy(rhi, px_buf[1]);
    kly_rhi_buffer_destroy(rhi, counts);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    room_free(&rm);
    gpu_done(rhi);
}

KLY_TEST(render_oblique_portal_view_clips_on_gpu) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 64 };
    Room rm;
    room_init(&rm);
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyRenderZone *z = kly_renderer_zone_create(r, &rm.batch, rm.mats, 2);
    /* Looking down -Z from (0,1,6) at the near box (z in [-1,1]) and the far
     * box behind it (z = -12). An oblique near plane at zone z = -4 removes
     * the near box so the far box shows: what a portal on that plane shows. */
    KlyViewZone vz = { z, kly_v3(0, -1, -6) };
    KlyMat4 view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, 0, -1), kly_v3(0, 1, 0));
    KlyMat4 proj = kly_mat4_perspective(50 * KLY_DEG2RAD, 1, 0.1f, 100.0f);
    KlyPlane plane = kly_plane_from_point_normal(kly_v3(0, 0, -10), kly_v3(0, 0, -1)); /* camera-relative */
    KlyMat4 oblique = kly_projection_oblique(proj, kly_plane_to_view(plane, view));
    KlyBuffer px[2] = { host_buffer(rhi, W * H * 4), host_buffer(rhi, W * H * 4) };
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    for (int i = 0; i < 2; i++) {
        KlyRenderView v = { .view = view, .proj = i ? oblique : proj, .width = W, .height = H,
                            .clear_color = { 0, 0, 0, 1 }, .sun_direction = { 0, 0, 1 }, .sun_color = { 1, 1, 1 },
                            .zones = &vz, .zone_count = 1, .cull_flags = KLY_CULL_FRUSTUM };
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, i ? "portal0" : "main");
        readback_tex(g, vo.color, px[i]);
    }
    run_graph(rhi, g);
    const Rgba8 *normal = kly_rhi_buffer_map(rhi, px[0]), *portal = kly_rhi_buffer_map(rhi, px[1]);
    Rgba8 cn = normal[(H / 2) * W + W / 2], cp = portal[(H / 2) * W + W / 2];
    /* Both centres show a red front face (near box, then far box); the far
     * box covers far fewer pixels. */
    KLY_EXPECT(cn.r > 150 && cp.r > 150);
    uint32_t red_n = 0, red_p = 0;
    for (int i = 0; i < W * H; i++) {
        red_n += normal[i].r > 100 && normal[i].g < 60;
        red_p += portal[i].r > 100 && portal[i].g < 60;
    }
    KLY_EXPECT(red_p * 4 < red_n);
    KLY_EXPECT(red_p > 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px[0]);
    kly_rhi_buffer_destroy(rhi, px[1]);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    room_free(&rm);
    gpu_done(rhi);
}

KLY_TEST(render_world_shift_composite) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 64, H = 48 };
    KlyRenderer *r = kly_renderer_create(rhi, NULL);
    KlyBuffer px[3];
    for (int i = 0; i < 3; i++) px[i] = host_buffer(rhi, W * H * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    kly_rhi_frame_begin(rhi);
    /* Two worlds seen from the same camera; here just their skies. */
    KlyRenderView from = { .view = kly_mat4_identity(), .proj = kly_mat4_identity(), .width = W, .height = H,
                           .clear_color = { 1, 0, 0, 1 } };
    KlyRenderView to = from;
    to.clear_color = kly_v4(0, 0, 1, 1);
    KlyViewOutputs a = kly_render_add_view(g, r, &from, "material");
    KlyViewOutputs b = kly_render_add_view(g, r, &to, "spirit");
    KlyShiftEffect fx[3] = { KLY_SHIFT_CROSSFADE, KLY_SHIFT_DISSOLVE, KLY_SHIFT_RADIAL_WIPE };
    float ts[3] = { 0.25f, 0.5f, 0.5f };
    for (int i = 0; i < 3; i++) {
        KlyShiftComposite c = { a.color, a.depth, b.color, b.depth, ts[i], fx[i], { 0.5f, 0.5f } };
        readback_tex(g, kly_render_add_shift_composite(g, r, &c), px[i]);
    }
    run_graph(rhi, g);
    const Rgba8 *cross = kly_rhi_buffer_map(rhi, px[0]), *dis = kly_rhi_buffer_map(rhi, px[1]), *wipe = kly_rhi_buffer_map(rhi, px[2]);
    KLY_EXPECT(near_rgb(cross[10 * W + 10], 0.75f, 0, 0.25f, 1));
    uint32_t blue = 0, other = 0;
    for (int i = 0; i < W * H; i++) {
        if (dis[i].b == 255 && dis[i].r == 0) blue++;
        else if (!(dis[i].r == 255 && dis[i].b == 0)) other++;
    }
    KLY_EXPECT_EQ_INT(other, 0); /* every pixel is one world or the other */
    KLY_EXPECT(blue > W * H * 4 / 10 && blue < W * H * 6 / 10);
    KLY_EXPECT(near_rgb(wipe[(H / 2) * W + W / 2], 0, 0, 1, 0)); /* centre already shifted */
    KLY_EXPECT(near_rgb(wipe[0], 1, 0, 0, 0));                   /* corner not yet */
    kly_rg_destroy(g);
    for (int i = 0; i < 3; i++) kly_rhi_buffer_destroy(rhi, px[i]);
    kly_renderer_destroy(r);
    gpu_done(rhi);
}

/* ---- Texture streaming ------------------------------------------------------------------ */

/* Acquire never blocks; the small mips arrive first, then the mips the
 * zone's size on screen needs; far away (or over budget) only the tail
 * stays. Pixels show the material constant until the first upload lands.
 * Every frame waits for the loader threads (kly_renderer_wait_textures):
 * they run at low priority, so on a busy machine a load could otherwise
 * still be in flight frames later and the frame counts below would not
 * hold (a stale near load landing after the zone went far). */
KLY_TEST(render_texture_streaming_by_screen_need) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { TS = 512, MIPS = 10, W = 64, H = 64 };
    uint8_t *mip_data[MIPS];
    KlyTextureMip mips[MIPS];
    for (uint32_t m = 0; m < MIPS; m++) {
        uint32_t s = TS >> m;
        mip_data[m] = kly_alloc((size_t)s * s * 4);
        for (uint32_t i = 0; i < s * s; i++) {
            uint8_t *p = &mip_data[m][i * 4];
            p[0] = (uint8_t)(m * 25), p[1] = (uint8_t)(200 - m * 15), p[2] = (uint8_t)(60 + m * 10), p[3] = 255;
        }
        mips[m] = (KlyTextureMip){ mip_data[m], (uint64_t)s * s * 4 };
    }
    KlyRenderer *r = kly_renderer_create(rhi, &(KlyRendererDesc){ .texture_streaming = true });
    KLY_REQUIRE(r != NULL);
    const uint64_t guid = 0x7e57;
    uint32_t idx = kly_renderer_texture_acquire(r, guid, &(KlyRenderTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = TS,
                                                                                   .height = TS, .mip_count = MIPS, .mips = mips });
    for (uint32_t m = 0; m < MIPS; m++) kly_free(mip_data[m]); /* copied: no source given */
    KLY_REQUIRE(idx != KLY_BINDLESS_NONE && (idx & KLY_TEXTURE_STREAMED));
    KlyTextureResidency res;
    KLY_REQUIRE(kly_renderer_texture_residency(r, guid, &res));
    KLY_EXPECT(res.streamed && res.resident_mip == res.mip_count); /* nothing yet, and no wait */
    TestMesh grid = make_grid(8, 4, 0);
    KlyCookMesh cm = { 1, mesh_view(&grid) };
    KlyCookInstance in = { 0, kly_mat4_identity(), 1 };
    KlyMaterialDesc mats[2];
    for (int i = 0; i < 2; i++) mats[i] = (KlyMaterialDesc){ .base_color = { 1, 1, 1, 1 }, .base_color_texture = idx };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &in, .instance_count = 1,
                                                  .materials = mats, .material_count = 2 }, &b));
    KlyRenderZone *z = kly_renderer_zone_create(r, &b, mats, 2);
    kly_renderer_zone_adopt_textures(z, &guid, 1);
    KlyBuffer px = host_buffer(rhi, W * H * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyMat4 proj = kly_mat4_perspective(60 * KLY_DEG2RAD, 1.0f, 0.1f, 1000.0f);
    Rgba8 first = { 0 }, last = { 0 };
    uint32_t resident_near = 99, resident_far = 99, resident_tight = 99;
    for (int f = 0; f < 18; f++) {
        float dist = f < 6 ? 4.0f : 400.0f; /* mips are read on the loader thread, copied the frame after */
        if (f == 12) kly_renderer_set_texture_budget(r, 1); /* nothing fits: the tail only */
        KlyVec3 eye = kly_v3(2, dist, 2.5f);
        KlyViewZone vz = { z, kly_v3_neg(eye) };
        KlyRenderView v = { .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3_sub(kly_v3(2, 0, 2), eye), kly_v3(0, 0, -1)),
                            .proj = proj, .width = W, .height = H, .clear_color = { 0, 0, 0, 1 },
                            .sun_direction = { 0, 1, 0 }, .sun_color = { 0.8f, 0.8f, 0.8f }, .ambient = { 0.2f, 0.2f, 0.2f },
                            .zones = &vz, .zone_count = 1 };
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        readback_tex(g, vo.color, px);
        run_graph(rhi, g);
        const Rgba8 *img = kly_rhi_buffer_map(rhi, px);
        if (f == 0) first = img[(H / 2) * W + W / 2];
        if (f == 5) last = img[(H / 2) * W + W / 2];
        kly_renderer_wait_textures(r); /* the next frame copies this frame's loads, the one after shows them */
        KLY_REQUIRE(kly_renderer_texture_residency(r, guid, &res));
        if (f == 5) resident_near = res.resident_mip;
        if (f == 11) resident_far = res.resident_mip;
        if (f == 17) resident_tight = res.resident_mip;
    }
    fprintf(stderr, "    streaming: resident mip near %u, far %u, over budget %u; centre %d,%d,%d -> %d,%d,%d\n", resident_near,
            resident_far, resident_tight, first.r, first.g, first.b, last.r, last.g, last.b);
    KLY_EXPECT(resident_near <= 1);         /* ~180 px on screen: mip 1 (256 px) */
    KLY_EXPECT_EQ_INT(resident_far, 2);     /* far away: the 128 px tail */
    KLY_EXPECT_EQ_INT(resident_tight, 2);   /* over budget: the tail */
    KLY_EXPECT(abs(first.r - first.g) < 8); /* fallback: the white material constant */
    KLY_EXPECT(last.g > last.r + 60);       /* the texture */
    uint64_t resident, uploading;
    kly_renderer_texture_memory(r, &resident, &uploading);
    KLY_EXPECT(resident > 0 && uploading == 0);
    /* a need floor (a texture drawn by something other than zones) keeps
     * its mips while the zone is far away or out of every view */
    kly_renderer_set_texture_budget(r, 0);
    kly_renderer_texture_set_need_floor(r, guid, (float)TS);
    for (int f = 0; f < 3; f++) { /* no zone in the view: loaded, copied, published */
        KlyRenderView v = { .view = kly_mat4_identity(), .proj = proj, .width = W, .height = H, .clear_color = { 0, 0, 0, 1 } };
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
        readback_tex(g, vo.color, px);
        run_graph(rhi, g);
        kly_renderer_wait_textures(r);
        KLY_REQUIRE(kly_renderer_texture_residency(r, guid, &res));
    }
    KLY_EXPECT_EQ_INT(res.resident_mip, 0);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
    kly_renderer_zone_destroy(r, z);
    KLY_EXPECT_EQ_INT(kly_renderer_texture_count(r), 0);
    kly_renderer_destroy(r);
    kly_zone_batch_free(&b);
    mesh_free(&grid);
    gpu_done(rhi);
}

/* Several loader threads read mips concurrently; every load fills its own
 * staging buffer and finished loads are published in texture order, so
 * the frames are the same for one loader and for four. */
static bool streamed_frames(KlyRhi *rhi, uint32_t loaders, uint8_t *out, uint32_t w, uint32_t h) {
    enum { TS = 128, MIPS = 8, NT = 8 };
    KlyRenderer *r = kly_renderer_create(rhi, &(KlyRendererDesc){ .texture_streaming = true, .texture_loaders = loaders });
    if (!r) return false;
    KlyMaterialDesc mats[NT];
    uint64_t guids[NT];
    for (uint32_t t = 0; t < NT; t++) {
        uint8_t *data[MIPS];
        KlyTextureMip mips[MIPS];
        for (uint32_t m = 0; m < MIPS; m++) {
            uint32_t s = TS >> m;
            data[m] = kly_alloc((size_t)s * s * 4);
            for (uint32_t i = 0; i < s * s; i++) {
                uint8_t *p = &data[m][i * 4];
                p[0] = (uint8_t)(t * 30 + (i % s) * 2), p[1] = (uint8_t)(255 - t * 25 - m * 9), p[2] = (uint8_t)((i / s) * 3 + m), p[3] = 255;
            }
            mips[m] = (KlyTextureMip){ data[m], (uint64_t)s * s * 4 };
        }
        guids[t] = 0x10ad0 + t;
        uint32_t idx = kly_renderer_texture_acquire(r, guids[t], &(KlyRenderTextureDesc){ .format = KLY_FORMAT_RGBA8_UNORM, .width = TS,
                                                                                         .height = TS, .mip_count = MIPS, .mips = mips });
        for (uint32_t m = 0; m < MIPS; m++) kly_free(data[m]);
        mats[t] = (KlyMaterialDesc){ .base_color = { 1, 1, 1, 1 }, .base_color_texture = idx };
    }
    TestMesh grids[NT / 2];
    KlyCookMesh cm[NT / 2];
    KlyCookInstance in[NT / 2];
    for (uint32_t i = 0; i < NT / 2; i++) {
        grids[i] = make_grid(4, 2, 0);
        for (uint32_t k = 0; k < grids[i].nsub; k++) grids[i].subs[k].material = i * 2 + k;
        cm[i] = (KlyCookMesh){ 100 + i, mesh_view(&grids[i]) };
        in[i] = (KlyCookInstance){ i, kly_mat4_translate(kly_v3(-4.0f + 2.0f * (float)i, 0, -1)), 1 + i };
    }
    KlyZoneBatch b;
    bool ok = kly_zone_cook(&(KlyZoneCookDesc){ .meshes = cm, .mesh_count = NT / 2, .instances = in, .instance_count = NT / 2,
                                                .materials = mats, .material_count = NT }, &b);
    KlyRenderZone *z = ok ? kly_renderer_zone_create(r, &b, mats, NT) : NULL;
    if (z) kly_renderer_zone_adopt_textures(z, guids, NT);
    KlyBuffer px = host_buffer(rhi, (uint64_t)w * h * 4);
    KlyRenderGraph *g = kly_rg_create(rhi);
    KlyVec3 eye = kly_v3(0, 6, 1);
    for (int f = 0; z && f < 40; f++) {
        KlyViewZone vz = { z, kly_v3_neg(eye) };
        KlyRenderView v = { .view = kly_mat4_look_at(kly_v3(0, 0, 0), kly_v3(0, -1, -0.01f), kly_v3(0, 0, -1)),
                            .proj = kly_mat4_perspective(70 * KLY_DEG2RAD, (float)w / (float)h, 0.1f, 100.0f), .width = w,
                            .height = h, .clear_color = { 0, 0, 0, 1 }, .sun_direction = { 0, 1, 0 },
                            .sun_color = { 0.8f, 0.8f, 0.8f }, .ambient = { 0.2f, 0.2f, 0.2f }, .zones = &vz, .zone_count = 1 };
        kly_rhi_frame_begin(rhi);
        kly_rg_reset(g);
        readback_tex(g, kly_render_add_view(g, r, &v, "main").color, px);
        run_graph(rhi, g);
        kly_renderer_wait_textures(r);
        uint64_t resident, uploading;
        kly_renderer_texture_memory(r, &resident, &uploading);
        bool settled = uploading == 0;
        for (uint32_t t = 0; t < NT && settled; t++) {
            KlyTextureResidency res;
            settled = kly_renderer_texture_residency(r, guids[t], &res) && res.resident_mip == res.wanted_mip && !res.uploading;
        }
        if (settled && f > 4) break;
    }
    memcpy(out, kly_rhi_buffer_map(rhi, px), (size_t)w * h * 4);
    kly_rg_destroy(g);
    kly_rhi_buffer_destroy(rhi, px);
    kly_renderer_zone_destroy(r, z);
    kly_renderer_destroy(r);
    if (ok) kly_zone_batch_free(&b);
    for (uint32_t i = 0; i < NT / 2; i++) mesh_free(&grids[i]);
    return z != NULL;
}

KLY_TEST(render_texture_loader_threads_deterministic) {
    KlyRhi *rhi = gpu();
    if (!rhi) return;
    enum { W = 96, H = 48 };
    uint8_t *one = kly_alloc(W * H * 4), *four = kly_alloc(W * H * 4);
    KLY_REQUIRE(streamed_frames(rhi, 1, one, W, H));
    KLY_REQUIRE(streamed_frames(rhi, 4, four, W, H));
    uint32_t lit = 0;
    for (int i = 0; i < W * H; i++) lit += one[i * 4 + 1] > 40;
    fprintf(stderr, "    loader threads: %u textured pixels, frames %s\n", lit, memcmp(one, four, W * H * 4) ? "differ" : "equal");
    KLY_EXPECT(lit > W * H / 16); /* the four grids */
    KLY_EXPECT(memcmp(one, four, W * H * 4) == 0);
    kly_free(one);
    kly_free(four);
    gpu_done(rhi);
}

/* ---- World-shift geometry morphing ------------------------------------------------------- */

/* A mesh with a morph target (its pair's shape): the batch carries the
 * targets, culling bounds cover both shapes, and the vertex shader blends
 * by KlyViewZone.morph (here a box sliding from x = -3 to x = +3). */
KLY_TEST(render_geometry_morph_blends_paired_shapes) {
    TestMesh a = make_box(kly_v3(0.8f, 0.8f, 0.8f));
    KlyVec3 *target = KLY_NEW_ARRAY(KlyVec3, a.nv);
    for (uint32_t i = 0; i < a.nv; i++) {
        a.pos[i].x -= 3.0f;
        target[i] = kly_v3(a.pos[i].x + 6.0f, a.pos[i].y, a.pos[i].z);
    }
    KlyMeshData md = mesh_view(&a);
    md.morph_positions = target;
    md.morph_normals = a.nrm;
    KlyCookMesh cm = { 9, md };
    KlyCookInstance in = { 0, at(0, 0, -10), 1 };
    KlyZoneBatch b;
    KLY_REQUIRE(kly_zone_cook(&(KlyZoneCookDesc){ .meshes = &cm, .mesh_count = 1, .instances = &in, .instance_count = 1 }, &b));
    KLY_REQUIRE(b.morph != NULL);
    float lo = INFINITY, hi = -INFINITY;
    for (uint32_t c = 0; c < b.cluster_count; c++) lo = fminf(lo, b.clusters[c].aabb_min[0]), hi = fmaxf(hi, b.clusters[c].aabb_max[0]);
    KLY_EXPECT(lo < -3.5f && hi > 3.5f); /* both shapes inside the culling bounds */
    KlyRhi *rhi = gpu();
    if (rhi) {
        enum { W = 96, H = 48 };
        KlyRenderer *r = kly_renderer_create(rhi, NULL);
        KlyMaterialDesc mat = { .base_color = { 1, 1, 1, 1 }, .base_color_texture = KLY_BINDLESS_NONE };
        KlyRenderZone *z = kly_renderer_zone_create(r, &b, &mat, 1);
        KlyBuffer px = host_buffer(rhi, W * H * 4);
        KlyRenderGraph *g = kly_rg_create(rhi);
        float lit_x[3];
        const float ts[3] = { 0, 0.5f, 1 };
        for (int k = 0; k < 3; k++) {
            KlyViewZone vz = { z, kly_v3(0, 0, 0), 0, false, ts[k] };
            KlyRenderView v = { .view = kly_mat4_identity(), .proj = kly_mat4_perspective(1.2f, 2.0f, 0.1f, 100.0f), .width = W,
                                .height = H, .clear_color = { 0, 0, 0, 1 }, .sun_direction = { 0, 0, 1 }, .sun_color = { 1, 1, 1 },
                                .ambient = { 0.3f, 0.3f, 0.3f }, .zones = &vz, .zone_count = 1,
                                .cull_flags = KLY_CULL_FRUSTUM | KLY_CULL_CONE };
            kly_rhi_frame_begin(rhi);
            kly_rg_reset(g);
            KlyViewOutputs vo = kly_render_add_view(g, r, &v, "main");
            readback_tex(g, vo.color, px);
            run_graph(rhi, g);
            const Rgba8 *img = kly_rhi_buffer_map(rhi, px);
            double sx = 0, n = 0;
            for (int y = 0; y < H; y++)
                for (int x = 0; x < W; x++)
                    if (img[y * W + x].r > 40) sx += x, n++;
            lit_x[k] = n ? (float)(sx / n) : -1;
        }
        fprintf(stderr, "    morph: box centre at x = %.1f, %.1f, %.1f px\n", (double)lit_x[0], (double)lit_x[1], (double)lit_x[2]);
        KLY_EXPECT(lit_x[0] > 0 && lit_x[0] < W * 0.4f);
        KLY_EXPECT(fabsf(lit_x[1] - W * 0.5f) < 3.0f);
        KLY_EXPECT(lit_x[2] > W * 0.6f);
        kly_rg_destroy(g);
        kly_rhi_buffer_destroy(rhi, px);
        kly_renderer_zone_destroy(r, z);
        kly_renderer_destroy(r);
        gpu_done(rhi);
    }
    kly_zone_batch_free(&b);
    kly_free(target);
    mesh_free(&a);
}
