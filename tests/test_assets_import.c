/* Importers and cooked formats: glTF meshes/materials/nodes/extras, portal
 * extraction, images (PNG, HDR, KTX2), audio, JSON -> KDL, and the cooked
 * readers' validation. Fixtures are generated in code. */
#include "kly_test.h"
#include "assets/assets_internal.h"
#include "fixtures/asset_fixtures.h"
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/kdl.h"

#include <stb_image_write.h>

static char g_proj[512];

static const char *new_project(const char *name) {
    snprintf(g_proj, sizeof g_proj, "%s/%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(g_proj);
    char assets[600];
    snprintf(assets, sizeof assets, "%s/assets", g_proj);
    kly_fs_mkdirs(assets);
    return g_proj;
}

static const char *assets_dir(void) {
    static char d[600];
    snprintf(d, sizeof d, "%s/assets", g_proj);
    return d;
}

/* Opens the project, cooks synchronously, and maps one asset's output. */
typedef struct Cooked {
    KlyAssetDb *db;
    KlyMappedFile file;
    uint64_t ref;
    KlyAssetInfo info;
} Cooked;

static bool cook_one(Cooked *c, const char *rel) {
    memset(c, 0, sizeof *c);
    c->db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = g_proj });
    kly_assets_cook(c->db);
    kly_assets_update(c->db);
    c->ref = kly_assets_find(c->db, rel);
    kly_assets_info(c->db, c->ref, &c->info);
    return kly_assets_map(c->db, c->ref, &c->file);
}

static void cooked_done(Cooked *c) {
    kly_cooked_unmap(&c->file);
    kly_assets_close(c->db);
}

/* ---- glTF ---- */

KLY_TEST(import_gltf_meshes_materials_nodes) {
    new_project("gltf");
    /* Image the material refers to. */
    uint8_t px[16] = { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255 };
    FxBytes png = { 0 };
    stbi_write_png_to_func(fx_write_cb, &png, 2, 2, 4, px, 8);
    char p[1024];
    snprintf(p, sizeof p, "%s/tex", assets_dir());
    kly_fs_mkdirs(p);
    snprintf(p, sizeof p, "%s/tex/albedo.png", assets_dir());
    kly_fs_write(p, png.data, png.len);
    kly_vec_free(&png);

    /* Cube with normals; a second mesh (triangle) with no normals or UVs. */
    static const float tri_pos[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    GPrim cube = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL };
    GPrim tri = { tri_pos, NULL, NULL, 3, NULL, 0, 1, NULL };
    GMesh meshes[2] = { { "Cube", &cube, 1, "{\"kly_socket\":\"wall\",\"layer\":2}" }, { "Tri", &tri, 1, NULL } };
    GMat mats[2] = { { "Stone", { 0.5f, 0.25f, 1, 1 }, 0.25f, 0.75f, "../tex/albedo.png", NULL, 1 },
                     { "Plain", { 1, 1, 1, 1 }, 1, 1, "missing.png", NULL, 0 } };
    /* Node 0 has child 2, which has child 1: written depth-first. */
    GNode nodes[3] = { { "Root", -1, { 2 }, 1, { 1, 2, 3 }, "{\"spawn\":true}" },
                       { "Leaf", 1, { 0 }, 0, { 0, 0, 0 }, NULL },
                       { "Mid", 0, { 1 }, 1, { 0, 5, 0 }, NULL } };
    GModel m = { meshes, 2, mats, 2, nodes, 3 };
    snprintf(p, sizeof p, "%s/models", assets_dir());
    kly_fs_mkdirs(p);
    KLY_REQUIRE(fx_write_gltf(p, "kit", &m));

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "models/kit.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_EXPECT_EQ_U64(v.header->source_guid, c.ref);
    KLY_EXPECT_EQ_INT(v.mesh_count, 2);
    KLY_EXPECT_EQ_INT(v.submesh_count, 2);
    KLY_EXPECT_EQ_INT(v.index_count, 39);
    KLY_EXPECT_EQ_INT(v.vertex_count, 27);
    KLY_EXPECT(v.skin == NULL);
    KLY_EXPECT_STR(kly_cooked_str(&v, v.meshes[0].name), "Cube");

    const KlyCookedSubmesh *s0 = &v.submeshes[0];
    KLY_EXPECT_EQ_INT(s0->material, 0);
    KLY_EXPECT(s0->flags & KLY_SUBMESH_HAS_UV);
    for (int k = 0; k < 3; ++k) {
        KLY_EXPECT_NEAR(s0->aabb_min[k], -1, 0);
        KLY_EXPECT_NEAR(s0->aabb_max[k], 1, 0);
    }
    /* Indices stay in range of their submesh. */
    for (uint32_t i = 0; i < s0->index_count; ++i) KLY_EXPECT(v.indices[s0->first_index + i] < s0->vertex_count);
    /* Generated tangents are unit length and perpendicular to the normal. */
    for (uint32_t i = 0; i < s0->vertex_count; ++i) {
        const KlyCookedVertex *vx = &v.vertices[s0->base_vertex + i];
        KlyVec3 n = kly_v3(vx->normal[0], vx->normal[1], vx->normal[2]);
        KlyVec3 t = kly_v3(vx->tangent[0], vx->tangent[1], vx->tangent[2]);
        KLY_EXPECT_NEAR(kly_v3_len(t), 1.0, 1e-5);
        KLY_EXPECT_NEAR(kly_v3_dot(n, t), 0.0, 1e-5);
        KLY_EXPECT(vx->tangent[3] == 1.0f || vx->tangent[3] == -1.0f);
    }
    /* The triangle had no normals: generated from the winding (+z). */
    const KlyCookedSubmesh *s1 = &v.submeshes[1];
    KLY_EXPECT_EQ_INT(s1->base_vertex, s0->vertex_count);
    for (uint32_t i = 0; i < 3; ++i) KLY_EXPECT_NEAR(v.vertices[s1->base_vertex + i].normal[2], 1.0, 1e-6);

    /* Materials: PBR factors, flags, texture GUID resolved via the sidecar. */
    KLY_REQUIRE(v.material_count == 2);
    const KlyCookedMaterial *mat = &v.materials[0];
    KLY_EXPECT_STR(kly_cooked_str(&v, mat->name), "Stone");
    KLY_EXPECT_NEAR(mat->base_color[1], 0.25, 1e-6);
    KLY_EXPECT_NEAR(mat->metallic, 0.25, 1e-6);
    KLY_EXPECT_NEAR(mat->roughness, 0.75, 1e-6);
    KLY_EXPECT(mat->flags & KLY_MATERIAL_DOUBLE_SIDED);
    KLY_EXPECT_EQ_U64(mat->base_color_tex.image_guid, kly_assets_find(c.db, "tex/albedo.png"));
    KLY_EXPECT_EQ_U64(v.materials[1].base_color_tex.image_guid, 0); /* not an asset */
    KLY_EXPECT(c.info.warnings >= 1);

    /* Nodes: parents precede children; local transforms kept. */
    KLY_REQUIRE(v.node_count == 3);
    KLY_EXPECT_STR(kly_cooked_str(&v, v.nodes[0].name), "Root");
    KLY_EXPECT_STR(kly_cooked_str(&v, v.nodes[1].name), "Mid");
    KLY_EXPECT_STR(kly_cooked_str(&v, v.nodes[2].name), "Leaf");
    KLY_EXPECT_EQ_INT(v.nodes[1].parent, 0);
    KLY_EXPECT_EQ_INT(v.nodes[2].parent, 1);
    KLY_EXPECT_EQ_INT(v.nodes[2].mesh, 1);
    KLY_EXPECT_NEAR(v.nodes[0].local[12], 1, 0);
    KLY_EXPECT_NEAR(v.nodes[0].local[14], 3, 0);
    KLY_EXPECT_NEAR(v.nodes[1].local[13], 5, 0);

    /* Extras pass through as JSON and convert to KDL for consumers. */
    const char *ex = kly_cooked_str(&v, v.meshes[0].extras);
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    KLY_EXPECT(kly_assets_json_to_kdl(ex, &doc, &doc.root));
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(kly_kdl_child(&doc.root, "kly_socket"), 0), ""), "wall");
    KLY_EXPECT_EQ_INT(kly_kdl_as_int(kly_kdl_get_arg(kly_kdl_child(&doc.root, "layer"), 0), 0), 2);
    kly_kdl_free(&doc);
    KLY_EXPECT(strstr(kly_cooked_str(&v, v.nodes[0].extras), "spawn") != NULL);
    cooked_done(&c);
}

KLY_TEST(import_gltf_optimization_preserves_triangles) {
    /* Same model cooked with and without meshoptimizer: identical sets of
     * triangles (as position triples), possibly in a different order. */
    new_project("meshopt");
    /* A 6x6 grid with shuffled-looking index order. */
    float pos[49 * 3];
    for (int y = 0; y < 7; ++y)
        for (int x = 0; x < 7; ++x) {
            pos[(y * 7 + x) * 3 + 0] = (float)x;
            pos[(y * 7 + x) * 3 + 1] = (float)y;
            pos[(y * 7 + x) * 3 + 2] = (float)((x * 3 + y * 5) % 4);
        }
    uint32_t idx[6 * 6 * 6];
    uint32_t n = 0;
    for (int q = 0; q < 36; ++q) {
        int cell = (q * 7) % 36, x = cell % 6, y = cell / 6;
        uint32_t a = (uint32_t)(y * 7 + x), b = a + 1, c = a + 7, d = a + 8;
        idx[n++] = a, idx[n++] = b, idx[n++] = d;
        idx[n++] = a, idx[n++] = d, idx[n++] = c;
    }
    GPrim prim = { pos, NULL, NULL, 49, idx, n, -1, NULL };
    GMesh mesh = { "Grid", &prim, 1, NULL };
    GModel m = { &mesh, 1, NULL, 0, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "grid", &m));

    float tris[2][216][9];
    for (int pass = 0; pass < 2; ++pass) {
        Cooked c;
        if (pass == 1) {
            KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = g_proj });
            kly_assets_set_setting(db, kly_assets_find(db, "grid.gltf"), "optimize", kly_kdl_bool(false));
            kly_assets_close(db);
        }
        KLY_REQUIRE(cook_one(&c, "grid.gltf"));
        KlyModelView v;
        KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
        KLY_REQUIRE(v.index_count == n);
        for (uint32_t t = 0; t < n / 3; ++t)
            for (int k = 0; k < 3; ++k) memcpy(&tris[pass][t][k * 3], v.vertices[v.indices[t * 3 + k]].position, 12);
        cooked_done(&c);
    }
    /* Every triangle of the optimised mesh appears (up to rotation) in the
     * unoptimised one. */
    uint32_t matched = 0;
    for (uint32_t t = 0; t < n / 3; ++t) {
        bool found = false;
        for (uint32_t u = 0; u < n / 3 && !found; ++u)
            for (int r = 0; r < 3 && !found; ++r) {
                bool eq = true;
                for (int k = 0; k < 3 && eq; ++k) eq = memcmp(&tris[0][t][k * 3], &tris[1][u][((k + r) % 3) * 3], 12) == 0;
                found = eq;
            }
        matched += found;
    }
    KLY_EXPECT_EQ_INT(matched, n / 3);
}

KLY_TEST(import_gltf_skinned_stream) {
    /* Mesh 0 static, mesh 1 skinned: SKIN covers every vertex, with zero
     * weights backfilled for the static primitive. */
    new_project("skin");
    static const float tri[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    static const uint16_t joints[12] = { 0, 1, 0, 0, 2, 3, 0, 0, 1, 0, 0, 0 };
    static const float weights[12] = { 0.75f, 0.25f, 0, 0, 0.5f, 0.5f, 0, 0, 1, 0, 0, 0 };
    GPrim stat = { tri, NULL, NULL, 3, NULL, 0, -1, NULL, NULL, NULL };
    GPrim skin = { tri, NULL, NULL, 3, NULL, 0, -1, NULL, joints, weights };
    GMesh meshes[2] = { { "Static", &stat, 1, NULL }, { "Skinned", &skin, 1, NULL } };
    GModel m = { meshes, 2, NULL, 0, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "rig", &m));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = g_proj });
    kly_assets_set_setting(db, kly_assets_find(db, "rig.gltf"), "optimize", kly_kdl_bool(false));
    kly_assets_close(db);
    Cooked c;
    KLY_REQUIRE(cook_one(&c, "rig.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_REQUIRE(v.skin != NULL);
    KLY_EXPECT(!(v.submeshes[0].flags & KLY_SUBMESH_SKINNED));
    KLY_EXPECT(v.submeshes[1].flags & KLY_SUBMESH_SKINNED);
    KLY_EXPECT_NEAR(v.skin[0].weights[0], 0.0, 0);
    const KlyCookedSkin *s = &v.skin[v.submeshes[1].base_vertex];
    KLY_EXPECT_EQ_INT(s[0].joints[1], 1);
    KLY_EXPECT_NEAR(s[0].weights[0], 0.75, 1e-6);
    KLY_EXPECT_EQ_INT(s[1].joints[1], 3);
    KLY_EXPECT_NEAR(s[2].weights[0], 1.0, 1e-6);
    KLY_EXPECT(v.skin2 == NULL); /* four influences: no second stream */
    cooked_done(&c);
}

/* JOINTS_1 / WEIGHTS_1 cook into the second skin stream (SKN2), parallel
 * to SKIN, zero for primitives with four influences or none. */
KLY_TEST(import_gltf_eight_influences) {
    new_project("skin8");
    static const float tri[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    static const uint16_t j0[12] = { 0, 1, 2, 3, 0, 1, 2, 3, 0, 0, 0, 0 };
    static const float w0[12] = { 0.1f, 0.1f, 0.1f, 0.1f, 0.25f, 0.25f, 0.25f, 0.25f, 1, 0, 0, 0 };
    static const uint16_t j1[12] = { 4, 5, 6, 7, 0, 0, 0, 0, 0, 0, 0, 7 };
    static const float w1[12] = { 0.1f, 0.1f, 0.1f, 0.3f, 0, 0, 0, 0, 0, 0, 0, 0 };
    GPrim stat = { tri, NULL, NULL, 3, NULL, 0, -1, NULL, NULL, NULL };
    GPrim four = { tri, NULL, NULL, 3, NULL, 0, -1, NULL, j0, w0 };
    GPrim eight = { tri, NULL, NULL, 3, NULL, 0, -1, NULL, j0, w0, NULL, NULL, j1, w1 };
    GMesh meshes[3] = { { "Static", &stat, 1, NULL }, { "Four", &four, 1, NULL }, { "Eight", &eight, 1, NULL } };
    GModel m = { meshes, 3, NULL, 0, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "rig8", &m));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = g_proj });
    kly_assets_set_setting(db, kly_assets_find(db, "rig8.gltf"), "optimize", kly_kdl_bool(false));
    kly_assets_close(db);
    Cooked c;
    KLY_REQUIRE(cook_one(&c, "rig8.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_EXPECT_EQ_INT(v.header->version, KLY_COOKED_MODEL_VERSION);
    KLY_REQUIRE(v.skin != NULL && v.skin2 != NULL);
    for (uint32_t i = 0; i < 6; ++i) /* the static and four-influence primitives */
        for (int k = 0; k < 4; ++k) KLY_EXPECT_NEAR(v.skin2[i].weights[k], 0.0, 0);
    const KlyCookedSkin *s = &v.skin[v.submeshes[2].base_vertex], *s2 = &v.skin2[v.submeshes[2].base_vertex];
    KLY_EXPECT_EQ_INT(s[0].joints[3], 3);
    KLY_EXPECT_EQ_INT(s2[0].joints[0], 4);
    KLY_EXPECT_EQ_INT(s2[0].joints[3], 7);
    KLY_EXPECT_NEAR(s2[0].weights[3], 0.3, 1e-6);
    KLY_EXPECT_NEAR(s2[1].weights[0], 0.0, 0);
    KLY_EXPECT_NEAR(s[2].weights[0], 1.0, 1e-6);
    cooked_done(&c);
}

/* ---- portals ---- */

KLY_TEST(import_portal_fit_rotated_rectangle) {
    /* A 2 x 3 rectangle in the plane z = 1 facing +z, rotated 30 degrees
     * in-plane, split into a 4-triangle fan around its centre. */
    double ang = 30.0 * 3.14159265358979323846 / 180.0, ca = cos(ang), sa = sin(ang);
    double corners[4][2] = { { -1, -1.5 }, { 1, -1.5 }, { 1, 1.5 }, { -1, 1.5 } };
    KlyVec3 pts[5];
    pts[0] = kly_v3(5, 7, 1);
    for (int i = 0; i < 4; ++i) {
        double x = corners[i][0] * ca - corners[i][1] * sa, y = corners[i][0] * sa + corners[i][1] * ca;
        pts[i + 1] = kly_v3((float)(5 + x), (float)(7 + y), 1);
    }
    uint32_t idx[12] = { 0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 1 };
    PortalFit fit;
    KLY_REQUIRE(portal_fit(pts, idx, 12, 1e-4f, &fit));
    KLY_EXPECT(fit.planar);
    KLY_EXPECT_NEAR(fit.normal.z, 1.0, 1e-6);
    KLY_EXPECT_NEAR(fit.d, -1.0, 1e-6);
    KLY_EXPECT_NEAR(fit.center.x, 5, 1e-5);
    KLY_EXPECT_NEAR(fit.center.y, 7, 1e-5);
    KLY_EXPECT_NEAR(fit.area, 6.0, 1e-4);
    /* Up is the rectangle side closest to +Y: the long side here. */
    KLY_EXPECT_NEAR(fit.half_extents[0], 1.0, 1e-5);
    KLY_EXPECT_NEAR(fit.half_extents[1], 1.5, 1e-5);
    KLY_EXPECT_NEAR(fit.up.x, -sa, 1e-5);
    KLY_EXPECT_NEAR(fit.up.y, ca, 1e-5);
    /* right x up = normal */
    KlyVec3 cr = kly_v3_cross(fit.right, fit.up);
    KLY_EXPECT(kly_v3_near(cr, fit.normal, 1e-5f));

    /* Reversed winding flips the normal (outward follows the winding). */
    uint32_t rev[12];
    for (int i = 0; i < 12; i += 3) rev[i] = idx[i], rev[i + 1] = idx[i + 2], rev[i + 2] = idx[i + 1];
    KLY_REQUIRE(portal_fit(pts, rev, 12, 1e-4f, &fit));
    KLY_EXPECT_NEAR(fit.normal.z, -1.0, 1e-6);

    /* Lift one corner: not planar at 1 mm, planar at 10 cm. */
    pts[2].z += 0.01f;
    KLY_REQUIRE(portal_fit(pts, idx, 12, 0.001f, &fit));
    KLY_EXPECT(!fit.planar);
    KLY_EXPECT(fit.max_deviation > 0.001f);
    KLY_REQUIRE(portal_fit(pts, idx, 12, 0.1f, &fit));
    KLY_EXPECT(fit.planar);

    /* Degenerate input is rejected. */
    KlyVec3 line[3] = { kly_v3(0, 0, 0), kly_v3(1, 0, 0), kly_v3(2, 0, 0) };
    uint32_t li[3] = { 0, 1, 2 };
    KLY_EXPECT(!portal_fit(line, li, 3, 0.001f, &fit));
}

KLY_TEST(import_portal_hexagon_min_rect_and_horizontal) {
    /* Regular hexagon (circumradius 1) in the floor plane facing +y: the
     * minimal rectangle is 2 x sqrt(3); up falls back to -Z. */
    KlyVec3 pts[7];
    pts[0] = kly_v3(0, 0, 0);
    for (int i = 0; i < 6; ++i) {
        double a = i * 3.14159265358979323846 / 3.0;
        pts[i + 1] = kly_v3((float)cos(a), 0, (float)-sin(a));
    }
    uint32_t idx[18];
    for (int i = 0; i < 6; ++i) idx[i * 3] = 0, idx[i * 3 + 1] = (uint32_t)(i + 1), idx[i * 3 + 2] = (uint32_t)((i + 1) % 6 + 1);
    PortalFit fit;
    KLY_REQUIRE(portal_fit(pts, idx, 18, 1e-4f, &fit));
    KLY_EXPECT_NEAR(fit.normal.y, 1.0, 1e-6);
    double area = 4.0 * fit.half_extents[0] * fit.half_extents[1];
    KLY_EXPECT_NEAR(area, 2.0 * sqrt(3.0), 1e-4);
    KLY_EXPECT(fabsf(fit.up.y) < 1e-6f);
    KLY_EXPECT(fit.up.z < 0 || fabsf(fit.up.z) < 0.9f);
}

KLY_TEST(import_gltf_portal_faces) {
    new_project("portal");
    /* Door frame: a cube (ordinary material) and a 2 x 3 quad at z = 0
     * facing -z with the KLY_PORTAL material (Blender duplicate name). A
     * second quad is flagged through mesh extras but bent (not planar). */
    static const float quad[12] = { 1, 0, 0, -1, 0, 0, -1, 3, 0, 1, 3, 0 }; /* CW from +z = faces -z */
    static const uint32_t qi[6] = { 0, 1, 2, 0, 2, 3 };
    static const float bent[12] = { 0, 0, 0, 1, 0, 0, 1, 1, 0.5f, 0, 1, 0 };
    GPrim prims[2] = { { fx_cube_pos, fx_cube_nrm, NULL, 24, fx_cube_idx, 36, 0, NULL },
                       { quad, NULL, NULL, 4, qi, 6, 1, NULL } };
    GPrim bent_prim = { bent, NULL, NULL, 4, qi, 6, -1, NULL };
    GPrim extra_prim = { quad, NULL, NULL, 4, qi, 6, -1, "{\"kly_portal\": true}" };
    GMesh meshes[3] = { { "Door", prims, 2, NULL }, { "Bent", &bent_prim, 1, "{\"kly_portal\":true}" },
                        { "Window", &extra_prim, 1, NULL } };
    GMat mats[2] = { { "Frame", { 1, 1, 1, 1 }, 0, 1, NULL, NULL, 0 },
                     { "KLY_PORTAL.001", { 1, 1, 1, 1 }, 0, 1, NULL, NULL, 0 } };
    GModel m = { meshes, 3, mats, 2, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "door", &m));

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "door.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_EXPECT(v.materials[1].flags & KLY_MATERIAL_PORTAL);
    KLY_EXPECT(!(v.materials[0].flags & KLY_MATERIAL_PORTAL));
    KLY_EXPECT(v.submeshes[1].flags & KLY_SUBMESH_PORTAL);
    KLY_EXPECT(v.submeshes[2].flags & KLY_SUBMESH_PORTAL); /* flagged, but rejected below */
    KLY_EXPECT_EQ_INT(c.info.warnings, 1);                  /* the bent one */
    KLY_REQUIRE(v.portal_count == 2);

    const KlyCookedPortal *pa = &v.portals[0];
    KLY_EXPECT_EQ_INT(pa->mesh, 0);
    KLY_EXPECT_EQ_INT(pa->submesh, 1);
    KLY_EXPECT_EQ_INT(pa->triangle_count, 2);
    KLY_EXPECT_NEAR(pa->plane[2], -1.0, 1e-6);
    KLY_EXPECT_NEAR(pa->plane[3], 0.0, 1e-6);
    KLY_EXPECT_NEAR(pa->center[1], 1.5, 1e-5);
    KLY_EXPECT_NEAR(pa->half_extents[0], 1.0, 1e-5);
    KLY_EXPECT_NEAR(pa->half_extents[1], 1.5, 1e-5);
    KLY_EXPECT_NEAR(pa->up[1], 1.0, 1e-6);
    KLY_EXPECT_NEAR(pa->right[0], -1.0, 1e-6); /* seen from the front (-z side), right is -x */
    KLY_EXPECT_EQ_INT(v.portals[1].mesh, 2);   /* primitive extras */
    cooked_done(&c);
}

/* Detail primitives (extras kly_detail on the primitive, mesh or
 * material) are drawn but left out of the collision triangles;
 * KHR_materials_emissive_strength scales the emissive factor. */
KLY_TEST(import_gltf_detail_and_emissive_strength) {
    new_project("detail");
    static const float quad[12] = { -1, 0, -1, 1, 0, -1, 1, 0, 1, -1, 0, 1 };
    static const uint32_t qi[6] = { 0, 2, 1, 0, 3, 2 };
    GPrim prims[3] = { { fx_cube_pos, fx_cube_nrm, NULL, 24, fx_cube_idx, 36, 0, NULL },
                       { quad, NULL, NULL, 4, qi, 6, 0, "{\"kly_detail\": true}" },
                       { fx_cube_pos, fx_cube_nrm, NULL, 24, fx_cube_idx, 36, 1, NULL } };
    GMesh mesh = { "Piece", prims, 3, NULL };
    GMat mats[2] = { { "Wall", { 1, 1, 1, 1 }, 0, 1, NULL, NULL, 0 },
                     { "Glow", { 1, 1, 1, 1 }, 0, 1, NULL, "{\"kly_detail\": true}", 0 } };
    GModel m = { &mesh, 1, mats, 2, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "piece", &m));
    /* the glow material emits, five times its factor */
    char path[1024];
    snprintf(path, sizeof path, "%s/piece.gltf", assets_dir());
    size_t n;
    char *text = kly_fs_read(path, &n);
    KLY_REQUIRE(text);
    const char *glow = "{\"name\":\"Glow\",";
    char *at = strstr(text, glow);
    KLY_REQUIRE(at);
    KlyStrBuf sb = { 0 };
    kly_sb_append(&sb, (KlyStr){ text, (size_t)(at - text) + strlen(glow) });
    kly_sb_append_c(&sb, "\"emissiveFactor\":[1,0.5,0.25],\"extensions\":{\"KHR_materials_emissive_strength\":"
                         "{\"emissiveStrength\":5}},");
    kly_sb_append_c(&sb, at + strlen(glow));
    KLY_REQUIRE(kly_fs_write(path, sb.data, sb.len));
    kly_sb_free(&sb);
    kly_free(text);

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "piece.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_REQUIRE(v.submesh_count == 3);
    KLY_EXPECT(!(v.submeshes[0].flags & KLY_SUBMESH_DETAIL));
    KLY_EXPECT(v.submeshes[1].flags & KLY_SUBMESH_DETAIL); /* primitive extras */
    KLY_EXPECT(v.submeshes[2].flags & KLY_SUBMESH_DETAIL); /* material extras */
    KLY_EXPECT_NEAR(v.materials[1].emissive[0], 5.0, 1e-5);
    KLY_EXPECT_NEAR(v.materials[1].emissive[1], 2.5, 1e-5);
    KLY_EXPECT_NEAR(v.materials[0].emissive[0], 0.0, 1e-6);
    /* collision: the first cube's 12 triangles only */
    KlyModelPoints pts = { 0 };
    KlyModelIndices idx = { 0 };
    kly_cooked_model_triangles(&v, kly_mat4_identity(), false, &pts, &idx);
    KLY_EXPECT_EQ_INT(idx.len, 36);
    kly_vec_free(&pts);
    kly_vec_free(&idx);
    cooked_done(&c);
}

/* ---- images ---- */

KLY_TEST(import_png_mips_and_srgb) {
    new_project("png");
    uint8_t px[4 * 4 * 4];
    for (int i = 0; i < 16; ++i) px[i * 4] = (uint8_t)(i * 16), px[i * 4 + 1] = 10, px[i * 4 + 2] = 20, px[i * 4 + 3] = 255;
    FxBytes png = { 0 };
    stbi_write_png_to_func(fx_write_cb, &png, 4, 4, 4, px, 16);
    char p[1024];
    snprintf(p, sizeof p, "%s/grad.png", assets_dir());
    kly_fs_write(p, png.data, png.len);
    snprintf(p, sizeof p, "%s/grad_n.png", assets_dir());
    kly_fs_write(p, png.data, png.len);
    kly_vec_free(&png);

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "grad.png"));
    KlyImageView iv;
    KLY_REQUIRE(kly_cooked_image_view(c.file.data, c.file.size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->format, KLY_PIXEL_RGBA8_SRGB);
    KLY_EXPECT_EQ_INT(iv.info->mip_count, 3);
    KLY_EXPECT(!(iv.info->flags & KLY_IMAGE_HAS_ALPHA));
    KLY_EXPECT_EQ_INT(iv.mips[1].width, 2);
    KLY_EXPECT_EQ_INT(iv.mips[2].width, 1);
    const uint8_t *m0 = iv.pixels + iv.mips[0].offset, *m1 = iv.pixels + iv.mips[1].offset;
    KLY_EXPECT_EQ_INT(m0[5 * 4], 80);
    /* mip1 texel (0,0) averages texels 0,1,4,5: red (0+16+64+80)/4 = 40. */
    KLY_EXPECT_EQ_INT(m1[0], 40);
    KLY_EXPECT_EQ_INT(m1[1], 10);
    const uint8_t *m2 = iv.pixels + iv.mips[2].offset;
    KLY_EXPECT_EQ_INT(m2[0], 120); /* mean of 0..240 step 16 */

    uint64_t nref = kly_assets_find(c.db, "grad_n.png");
    KlyMappedFile nf;
    KLY_REQUIRE(kly_assets_map(c.db, nref, &nf));
    KLY_REQUIRE(kly_cooked_image_view(nf.data, nf.size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->format, KLY_PIXEL_RGBA8_UNORM);
    kly_cooked_unmap(&nf);
    cooked_done(&c);
}

KLY_TEST(import_hdr_and_tga) {
    new_project("hdr");
    float hdr[2 * 2 * 3] = { 4.0f, 0.5f, 0.25f, 1, 1, 1, 2, 2, 2, 0.125f, 8, 16 };
    FxBytes out = { 0 };
    stbi_write_hdr_to_func(fx_write_cb, &out, 2, 2, 3, hdr);
    char p[1024];
    snprintf(p, sizeof p, "%s/sky.hdr", assets_dir());
    kly_fs_write(p, out.data, out.len);
    kly_vec_clear(&out);
    uint8_t rgba[2 * 2 * 4] = { 1, 2, 3, 128, 4, 5, 6, 255, 7, 8, 9, 255, 10, 11, 12, 255 };
    stbi_write_tga_to_func(fx_write_cb, &out, 2, 2, 4, rgba);
    snprintf(p, sizeof p, "%s/decal.tga", assets_dir());
    kly_fs_write(p, out.data, out.len);
    kly_vec_free(&out);

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "sky.hdr"));
    KlyImageView iv;
    KLY_REQUIRE(kly_cooked_image_view(c.file.data, c.file.size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->format, KLY_PIXEL_RGBA32_FLOAT);
    const float *f = (const float *)(const void *)(iv.pixels + iv.mips[0].offset);
    KLY_EXPECT_NEAR(f[0], 4.0, 0.05); /* RGBE keeps ~1% precision */
    KLY_EXPECT_NEAR(f[3], 1.0, 0);
    KLY_EXPECT_EQ_INT(iv.info->mip_count, 2);

    uint64_t tga = kly_assets_find(c.db, "decal.tga");
    KlyMappedFile tf;
    KLY_REQUIRE(kly_assets_map(c.db, tga, &tf));
    KLY_REQUIRE(kly_cooked_image_view(tf.data, tf.size, &iv));
    KLY_EXPECT(iv.info->flags & KLY_IMAGE_HAS_ALPHA);
    KLY_EXPECT_EQ_INT(iv.pixels[3], 128);
    kly_cooked_unmap(&tf);
    cooked_done(&c);
}

KLY_TEST(import_ktx2_container) {
    new_project("ktx2");
    char p[1024];
    /* RGBA8 4x4 with 3 mip levels. */
    uint8_t l0[64], l1[16], l2[4];
    for (int i = 0; i < 64; ++i) l0[i] = (uint8_t)i;
    for (int i = 0; i < 16; ++i) l1[i] = (uint8_t)(100 + i);
    for (int i = 0; i < 4; ++i) l2[i] = (uint8_t)(200 + i);
    const uint8_t *levels[3] = { l0, l1, l2 };
    uint64_t sizes[3] = { 64, 16, 4 };
    snprintf(p, sizeof p, "%s/a.ktx2", assets_dir());
    KLY_REQUIRE(fx_write_ktx2(p, 43, 4, 4, 3, levels, sizes, 0));
    /* BC7 8x8: 4 blocks of 16 bytes. */
    uint8_t bc[64];
    for (int i = 0; i < 64; ++i) bc[i] = (uint8_t)(i ^ 0x5a);
    const uint8_t *bcl[1] = { bc };
    uint64_t bcs[1] = { 64 };
    snprintf(p, sizeof p, "%s/b.ktx2", assets_dir());
    KLY_REQUIRE(fx_write_ktx2(p, 145, 8, 8, 1, bcl, bcs, 0));
    /* Rejected: zstd supercompression, and a level of the wrong size. */
    snprintf(p, sizeof p, "%s/zstd.ktx2", assets_dir());
    KLY_REQUIRE(fx_write_ktx2(p, 37, 8, 8, 1, bcl, bcs, 2));
    uint64_t wrong[1] = { 60 };
    snprintf(p, sizeof p, "%s/wrong.ktx2", assets_dir());
    KLY_REQUIRE(fx_write_ktx2(p, 145, 8, 8, 1, bcl, wrong, 0));

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "a.ktx2"));
    KlyImageView iv;
    KLY_REQUIRE(kly_cooked_image_view(c.file.data, c.file.size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->format, KLY_PIXEL_RGBA8_SRGB);
    KLY_EXPECT(iv.info->flags & KLY_IMAGE_FROM_KTX2);
    KLY_REQUIRE(iv.info->mip_count == 3);
    KLY_EXPECT(memcmp(iv.pixels + iv.mips[0].offset, l0, 64) == 0);
    KLY_EXPECT(memcmp(iv.pixels + iv.mips[1].offset, l1, 16) == 0);
    KLY_EXPECT(memcmp(iv.pixels + iv.mips[2].offset, l2, 4) == 0);

    KlyMappedFile bf;
    KLY_REQUIRE(kly_assets_map(c.db, kly_assets_find(c.db, "b.ktx2"), &bf));
    KLY_REQUIRE(kly_cooked_image_view(bf.data, bf.size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->format, KLY_PIXEL_BC7_UNORM);
    KLY_EXPECT(kly_pixel_format_is_compressed(KLY_PIXEL_BC7_UNORM));
    KLY_EXPECT_EQ_U64(iv.mips[0].size, 64);
    kly_cooked_unmap(&bf);

    KlyAssetInfo info;
    kly_assets_info(c.db, kly_assets_find(c.db, "zstd.ktx2"), &info);
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_FAILED);
    kly_assets_info(c.db, kly_assets_find(c.db, "wrong.ktx2"), &info);
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_FAILED);
    cooked_done(&c);
}

/* ---- audio ---- */

KLY_TEST(import_audio_pcm_and_stream) {
    new_project("audio");
    char p[1024];
    snprintf(p, sizeof p, "%s/beep.wav", assets_dir());
    KLY_REQUIRE(fx_write_sine_wav(p, 44100, 2, 4410, 1000.0f, 0.5f));
    snprintf(p, sizeof p, "%s/music.wav", assets_dir());
    KLY_REQUIRE(fx_write_sine_wav(p, 8000, 1, 8000 * 12, 220.0f, 0.25f)); /* 12 s: streamed */
    snprintf(p, sizeof p, "%s/bad.ogg", assets_dir());
    kly_fs_write(p, "OggS-not-really", 15);

    Cooked c;
    KLY_REQUIRE(cook_one(&c, "beep.wav"));
    KlyAudioView av;
    KLY_REQUIRE(kly_cooked_audio_view(c.file.data, c.file.size, &av));
    KLY_EXPECT_EQ_INT(av.info->encoding, KLY_AUDIO_PCM_S16);
    KLY_EXPECT_EQ_INT(av.info->sample_rate, 44100);
    KLY_EXPECT_EQ_INT(av.info->channels, 2);
    KLY_EXPECT_EQ_U64(av.info->frame_count, 4410);
    const int16_t *pcm = (const int16_t *)av.data;
    int16_t peak = 0;
    for (uint64_t i = 0; i < av.info->frame_count * 2; ++i) peak = pcm[i] > peak ? pcm[i] : peak;
    KLY_EXPECT_NEAR(peak, 0.5 * 32767, 40);

    KlyMappedFile mf;
    KLY_REQUIRE(kly_assets_map(c.db, kly_assets_find(c.db, "music.wav"), &mf));
    KLY_REQUIRE(kly_cooked_audio_view(mf.data, mf.size, &av));
    KLY_EXPECT_EQ_INT(av.info->encoding, KLY_AUDIO_ENCODED);
    KLY_EXPECT_EQ_U64(av.info->frame_count, 8000 * 12);
    KLY_EXPECT(memcmp(av.data, "RIFF", 4) == 0);
    kly_cooked_unmap(&mf);

    KlyAssetInfo info;
    kly_assets_info(c.db, kly_assets_find(c.db, "bad.ogg"), &info);
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_FAILED);
    cooked_done(&c);
}

/* ---- JSON -> KDL ---- */

KLY_TEST(import_json_to_kdl) {
    KlyKdlDoc doc;
    kly_kdl_init(&doc);
    const char *json = "{ \"name\": \"Wall \\\"A\\\" \\u00e9\\ud83d\\ude00\", \"weight\": 3, \"scale\": 1.5e0,"
                       " \"flag\": false, \"none\": null, \"size\": [2, 3, -4.25],"
                       " \"sockets\": [ {\"face\": \"+x\", \"label\": \"door\"}, {\"face\": \"-x\"} ],"
                       " \"nested\": { \"deep\": { \"x\": 1 } }, \"empty\": {}, \"list\": [] }";
    KLY_REQUIRE(kly_assets_json_to_kdl(json, &doc, &doc.root));
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(kly_kdl_child(&doc.root, "name"), 0), ""),
                   "Wall \"A\" \xc3\xa9\xf0\x9f\x98\x80");
    KLY_EXPECT_EQ_INT(kly_kdl_get_arg(kly_kdl_child(&doc.root, "weight"), 0)->type, KLY_KDL_INT);
    KLY_EXPECT_NEAR(kly_kdl_as_float(kly_kdl_get_arg(kly_kdl_child(&doc.root, "scale"), 0), 0), 1.5, 0);
    KLY_EXPECT(!kly_kdl_as_bool(kly_kdl_get_arg(kly_kdl_child(&doc.root, "flag"), 0), true));
    KLY_EXPECT_EQ_INT(kly_kdl_get_arg(kly_kdl_child(&doc.root, "none"), 0)->type, KLY_KDL_NULL);
    const KlyKdlNode *size = kly_kdl_child(&doc.root, "size");
    KLY_REQUIRE(size && size->arg_count == 3);
    KLY_EXPECT_NEAR(kly_kdl_as_float(kly_kdl_get_arg(size, 2), 0), -4.25, 0);
    const KlyKdlNode *sockets = kly_kdl_child(&doc.root, "sockets");
    KLY_REQUIRE(sockets && sockets->child_count == 2);
    KLY_EXPECT_STR(kly_kdl_as_str(kly_kdl_get_arg(kly_kdl_child(sockets->first_child, "label"), 0), ""), "door");
    const KlyKdlNode *deep = kly_kdl_child(kly_kdl_child(&doc.root, "nested"), "deep");
    KLY_EXPECT(deep && kly_kdl_as_int(kly_kdl_get_arg(kly_kdl_child(deep, "x"), 0), 0) == 1);
    /* Round-trips through KDL text. */
    KlyStrBuf sb = { 0 };
    kly_kdl_write(&doc.root, &sb);
    KlyKdlDoc back;
    kly_kdl_init(&back);
    KLY_EXPECT(kly_kdl_parse(&back, kly_sb_str(&sb)));
    kly_kdl_free(&back);
    kly_sb_free(&sb);
    kly_kdl_free(&doc);

    const char *bad[] = { "{\"a\": }", "{\"a\": 1", "[1, 2", "{\"a\": \"\\x\"}", "{} trailing", "tru" };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(bad); ++i) {
        kly_kdl_init(&doc);
        KLY_EXPECT(!kly_assets_json_to_kdl(bad[i], &doc, &doc.root));
        kly_kdl_free(&doc);
    }
}

/* ---- cooked reader validation ---- */

KLY_TEST(import_cooked_readers_reject_corruption) {
    CookWriter w;
    cw_init(&w, KLY_COOKED_MODEL, 7, 9);
    KlyCookedVertex vtx[3] = { 0 };
    uint32_t idx[3] = { 0, 1, 2 };
    KlyCookedSubmesh sm = { 0, 3, 0, 3, -1, 0, { 0 }, { 0 } };
    KlyCookedMesh mesh = { cw_str(&w, "m"), 0, 1, 0 };
    cw_section(&w, KLY_FOURCC('V', 'E', 'R', 'T'), 3, vtx, sizeof vtx);
    cw_section(&w, KLY_FOURCC('I', 'N', 'D', 'X'), 3, idx, sizeof idx);
    cw_section(&w, KLY_FOURCC('S', 'U', 'B', 'M'), 1, &sm, sizeof sm);
    cw_section(&w, KLY_FOURCC('M', 'E', 'S', 'H'), 1, &mesh, sizeof mesh);
    CookOutput out = { 0 };
    cw_finish(&w, &out);
    cw_free(&w);

    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(out.bytes.data, out.bytes.len, &v));
    KLY_EXPECT_STR(kly_cooked_str(&v, v.meshes[0].name), "m");
    KLY_EXPECT(!kly_cooked_image_view(out.bytes.data, out.bytes.len, &(KlyImageView){ 0 })); /* wrong kind */
    KLY_EXPECT(!kly_cooked_model_view(out.bytes.data, out.bytes.len - 16, &v));               /* truncated */

    uint8_t *copy = (uint8_t *)kly_alloc(out.bytes.len);
    KlyCookedHeader *h = (KlyCookedHeader *)(void *)copy;
    KlyCookedSection *sec = (KlyCookedSection *)(void *)(copy + sizeof *h);
    memcpy(copy, out.bytes.data, out.bytes.len);
    h->version = 99;
    KLY_EXPECT(!kly_cooked_model_view(copy, out.bytes.len, &v));
    memcpy(copy, out.bytes.data, out.bytes.len);
    sec[0].size = 1u << 30; /* section past the end */
    KLY_EXPECT(!kly_cooked_model_view(copy, out.bytes.len, &v));
    memcpy(copy, out.bytes.data, out.bytes.len);
    sec[1].count = 4; /* count/size mismatch */
    KLY_EXPECT(!kly_cooked_model_view(copy, out.bytes.len, &v));
    memcpy(copy, out.bytes.data, out.bytes.len);
    ((KlyCookedSubmesh *)(void *)(copy + sec[2].offset))->index_count = 6; /* indexes past INDX */
    KLY_EXPECT(!kly_cooked_model_view(copy, out.bytes.len, &v));
    kly_free(copy);
    kly_vec_free(&out.bytes);
}

static void cooked_image(CookOutput *out, KlyCookedImageInfo info, const KlyCookedMip *mips, const void *pixels,
                         uint32_t pixel_bytes) {
    CookWriter w;
    cw_init(&w, KLY_COOKED_IMAGE, 1, 2);
    cw_section(&w, KLY_FOURCC('I', 'M', 'G', 'I'), 1, &info, sizeof info);
    cw_section(&w, KLY_FOURCC('M', 'I', 'P', 'S'), info.mip_count, mips, sizeof(KlyCookedMip) * info.mip_count);
    cw_section(&w, KLY_FOURCC('P', 'I', 'X', 'L'), pixel_bytes, pixels, pixel_bytes);
    cw_finish(&w, out);
    cw_free(&w);
}

static void cooked_audio(CookOutput *out, KlyCookedAudioInfo info, const void *data, uint32_t bytes) {
    CookWriter w;
    cw_init(&w, KLY_COOKED_AUDIO, 1, 2);
    cw_section(&w, KLY_FOURCC('A', 'U', 'D', 'I'), 1, &info, sizeof info);
    cw_section(&w, KLY_FOURCC('D', 'A', 'T', 'A'), 1, data, bytes);
    cw_finish(&w, out);
    cw_free(&w);
}

/* The image reader must not accept mips that are smaller than their
 * dimensions or a chain longer than the image: the renderer creates the
 * image and copies whole mips from those numbers. */
KLY_TEST(import_cooked_image_rejects_bad_mip_chains) {
    uint8_t px[64 + 16 + 4] = { 0 };
    KlyCookedMip good[3] = { { 4, 4, 0, 64 }, { 2, 2, 64, 16 }, { 1, 1, 80, 4 } };
    KlyCookedImageInfo info = { 4, 4, 3, KLY_PIXEL_RGBA8_UNORM, 0, { 0 } };
    CookOutput out = { 0 };
    KlyImageView iv;
    cooked_image(&out, info, good, px, sizeof px);
    KLY_EXPECT(kly_cooked_image_view(out.bytes.data, out.bytes.len, &iv));

    /* 16 mips of a 4x4 image, each claiming 4 bytes. */
    KlyCookedMip many[16];
    for (uint32_t i = 0; i < 16; ++i) many[i] = (KlyCookedMip){ 1, 1, 0, 4 };
    KlyCookedImageInfo long_chain = { 4, 4, 16, KLY_PIXEL_RGBA8_UNORM, 0, { 0 } };
    cooked_image(&out, long_chain, many, px, sizeof px);
    KLY_EXPECT(!kly_cooked_image_view(out.bytes.data, out.bytes.len, &iv));

    /* Mip 0 of a 4x4 RGBA8 image holding 4 bytes. */
    KlyCookedMip small[1] = { { 4, 4, 0, 4 } };
    KlyCookedImageInfo one = { 4, 4, 1, KLY_PIXEL_RGBA8_UNORM, 0, { 0 } };
    cooked_image(&out, one, small, px, sizeof px);
    KLY_EXPECT(!kly_cooked_image_view(out.bytes.data, out.bytes.len, &iv));

    /* Unknown format, zero size. */
    KlyCookedImageInfo unknown = { 4, 4, 1, KLY_PIXEL_UNKNOWN, 0, { 0 } };
    cooked_image(&out, unknown, good, px, sizeof px);
    KLY_EXPECT(!kly_cooked_image_view(out.bytes.data, out.bytes.len, &iv));
    KlyCookedImageInfo empty = { 0, 4, 1, KLY_PIXEL_RGBA8_UNORM, 0, { 0 } };
    cooked_image(&out, empty, good, px, sizeof px);
    KLY_EXPECT(!kly_cooked_image_view(out.bytes.data, out.bytes.len, &iv));
    kly_vec_free(&out.bytes);
}

/* frame_count * channels * 2 must not wrap around to the DATA size. */
KLY_TEST(import_cooked_audio_rejects_overflowing_frame_count) {
    int16_t pcm[4] = { 1, 2, 3, 4 };
    CookOutput out = { 0 };
    KlyAudioView av;
    cooked_audio(&out, (KlyCookedAudioInfo){ 48000, 2, 2, KLY_AUDIO_PCM_S16, { 0 } }, pcm, sizeof pcm);
    KLY_EXPECT(kly_cooked_audio_view(out.bytes.data, out.bytes.len, &av));
    /* 2^62 frames * 2 channels * 2 bytes = 2^64 = 0 (mod 2^64): an empty DATA section. */
    cooked_audio(&out, (KlyCookedAudioInfo){ 48000, 2, 1ull << 62, KLY_AUDIO_PCM_S16, { 0 } }, NULL, 0);
    KLY_EXPECT(!kly_cooked_audio_view(out.bytes.data, out.bytes.len, &av));
    /* 2^63 + 2 frames, mono: (2^64 + 4) wraps to the 4 bytes present. */
    cooked_audio(&out, (KlyCookedAudioInfo){ 48000, 1, (1ull << 63) + 2, KLY_AUDIO_PCM_S16, { 0 } }, pcm, 4);
    KLY_EXPECT(!kly_cooked_audio_view(out.bytes.data, out.bytes.len, &av));
    kly_vec_free(&out.bytes);
}

/* Deterministic mutation fuzzing of the cooked readers: whatever a view
 * accepts must be safe to walk the way the renderer, physics and mixer do
 * (ASan catches the rest). */
static uint64_t fuzz_next(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static void fuzz_mutate(uint8_t *b, size_t n, uint64_t *rng) {
    uint32_t edits = 1 + (uint32_t)(fuzz_next(rng) % 4);
    for (uint32_t e = 0; e < edits; ++e) {
        size_t at = (size_t)(fuzz_next(rng) % n);
        switch (fuzz_next(rng) % 4) {
        case 0: b[at] ^= (uint8_t)(1u << (fuzz_next(rng) % 8)); break;
        case 1: b[at] = (uint8_t)fuzz_next(rng); break;
        case 2: b[at] = 0xff; break;
        default: /* a whole little-endian word, aligned */
            at &= ~(size_t)3;
            if (at + 4 <= n) {
                uint32_t v = (uint32_t)fuzz_next(rng);
                memcpy(b + at, &v, 4);
            }
            break;
        }
    }
}

static uint32_t fuzz_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static uint64_t walk_model(const KlyModelView *v) {
    uint64_t sum = 0;
    for (uint32_t m = 0; m < v->mesh_count; ++m) {
        const KlyCookedMesh *cm = &v->meshes[m];
        sum += strlen(kly_cooked_str(v, cm->name));
        for (uint32_t s = cm->first_submesh; s < cm->first_submesh + cm->submesh_count; ++s) {
            const KlyCookedSubmesh *sm = &v->submeshes[s];
            for (uint32_t i = 0; i < sm->index_count; ++i) sum += v->indices[sm->first_index + i];
            for (uint32_t i = 0; i < sm->vertex_count; ++i) sum += fuzz_bits(v->vertices[sm->base_vertex + i].position[0]);
            if (sm->material >= 0) sum += fuzz_bits(v->materials[sm->material].roughness);
            if (sm->material >= 0 && v->material_kmat) sum += v->material_kmat[sm->material];
            for (uint32_t i = 0; v->uv1 && i < sm->vertex_count; ++i) sum += fuzz_bits(v->uv1[(sm->base_vertex + i) * 2 + 1]);
            for (uint32_t i = 0; v->colors && i < sm->vertex_count; ++i) sum += fuzz_bits(v->colors[(sm->base_vertex + i) * 4 + 3]);
            for (uint32_t i = 0; v->skin && i < sm->vertex_count; ++i) sum += v->skin[sm->base_vertex + i].joints[3];
            for (uint32_t i = 0; v->skin2 && i < sm->vertex_count; ++i)
                sum += v->skin2[sm->base_vertex + i].joints[3] + fuzz_bits(v->skin2[sm->base_vertex + i].weights[1]);
        }
    }
    for (uint32_t n = 0; n < v->node_count; ++n) {
        if (v->nodes[n].parent >= 0) sum += (uint64_t)v->nodes[v->nodes[n].parent].mesh;
        if (v->nodes[n].mesh >= 0) sum += v->meshes[v->nodes[n].mesh].submesh_count;
    }
    return sum;
}

KLY_TEST(import_cooked_readers_fuzz) {
    /* Seeds: a small model, a 4x4 RGBA8 image with mips, a PCM clip. */
    CookOutput model = { 0 }, image = { 0 }, audio = { 0 };
    {
        CookWriter w;
        cw_init(&w, KLY_COOKED_MODEL, 7, 9);
        KlyCookedVertex vtx[4] = { 0 };
        uint32_t idx[6] = { 0, 1, 2, 2, 3, 0 };
        KlyCookedSubmesh sm[2] = { { 0, 3, 0, 3, 0, 0, { 0 }, { 0 } }, { 3, 3, 0, 4, -1, 0, { 0 }, { 0 } } };
        KlyCookedMaterial mat = { 0 };
        KlyCookedMesh mesh = { cw_str(&w, "mesh"), 0, 2, 0 };
        KlyCookedNode nodes[2] = { { cw_str(&w, "root"), -1, 0, 0, { 1 } }, { 0, 0, -1, 0, { 1 } } };
        float uv1[8] = { 0 }, col[16] = { 0 };
        uint64_t kmat = 77;
        KlyCookedSkin skin[4] = { { { 0, 1, 2, 3 }, { 0.25f, 0.25f, 0.25f, 0.25f } } },
                      skin2[4] = { { { 4, 5, 6, 7 }, { 0.5f, 0.5f, 0, 0 } } };
        cw_section(&w, KLY_FOURCC('V', 'E', 'R', 'T'), 4, vtx, sizeof vtx);
        cw_section(&w, KLY_FOURCC('S', 'K', 'I', 'N'), 4, skin, sizeof skin);
        cw_section(&w, KLY_FOURCC('S', 'K', 'N', '2'), 4, skin2, sizeof skin2);
        cw_section(&w, KLY_FOURCC('U', 'V', 'S', '1'), 4, uv1, sizeof uv1);
        cw_section(&w, KLY_FOURCC('C', 'O', 'L', 'R'), 4, col, sizeof col);
        cw_section(&w, KLY_FOURCC('M', 'K', 'M', 'T'), 1, &kmat, sizeof kmat);
        cw_section(&w, KLY_FOURCC('I', 'N', 'D', 'X'), 6, idx, sizeof idx);
        cw_section(&w, KLY_FOURCC('S', 'U', 'B', 'M'), 2, sm, sizeof sm);
        cw_section(&w, KLY_FOURCC('M', 'E', 'S', 'H'), 1, &mesh, sizeof mesh);
        cw_section(&w, KLY_FOURCC('M', 'A', 'T', 'L'), 1, &mat, sizeof mat);
        cw_section(&w, KLY_FOURCC('N', 'O', 'D', 'E'), 2, nodes, sizeof nodes);
        cw_finish(&w, &model);
        cw_free(&w);
    }
    uint8_t px[84];
    for (uint32_t i = 0; i < sizeof px; ++i) px[i] = (uint8_t)i;
    KlyCookedMip mips[3] = { { 4, 4, 0, 64 }, { 2, 2, 64, 16 }, { 1, 1, 80, 4 } };
    cooked_image(&image, (KlyCookedImageInfo){ 4, 4, 3, KLY_PIXEL_RGBA8_SRGB, 0, { 0 } }, mips, px, sizeof px);
    int16_t pcm[8] = { 0 };
    cooked_audio(&audio, (KlyCookedAudioInfo){ 22050, 2, 4, KLY_AUDIO_PCM_S16, { 0 } }, pcm, sizeof pcm);

    KlyModelView mv;
    KlyImageView iv;
    KlyAudioView av;
    KLY_REQUIRE(kly_cooked_model_view(model.bytes.data, model.bytes.len, &mv));
    KLY_REQUIRE(kly_cooked_image_view(image.bytes.data, image.bytes.len, &iv));
    KLY_REQUIRE(kly_cooked_audio_view(audio.bytes.data, audio.bytes.len, &av));

    const CookOutput *seeds[3] = { &model, &image, &audio };
    uint64_t rng = 0x9e3779b97f4a7c15ull, sink = 0;
    uint32_t accepted[3] = { 0 };
    for (uint32_t iter = 0; iter < 6000; ++iter) {
        uint32_t k = iter % 3;
        size_t n = seeds[k]->bytes.len;
        /* An exact-size heap copy, so ASan sees any read past the end. */
        uint8_t *b = (uint8_t *)kly_alloc(n);
        memcpy(b, seeds[k]->bytes.data, n);
        fuzz_mutate(b, n, &rng);
        if (k == 0 && kly_cooked_model_view(b, n, &mv)) {
            accepted[0]++;
            sink += walk_model(&mv);
        } else if (k == 1 && kly_cooked_image_view(b, n, &iv)) {
            accepted[1]++;
            const KlyCookedImageInfo *info = iv.info;
            for (uint32_t m = 0; m < info->mip_count; ++m) {
                uint64_t need = (uint64_t)KLY_MAX(info->width >> m, 1u) * KLY_MAX(info->height >> m, 1u) *
                                kly_pixel_format_block_bytes((KlyPixelFormat)info->format);
                if (!kly_pixel_format_is_compressed((KlyPixelFormat)info->format)) KLY_EXPECT(iv.mips[m].size >= need);
                for (uint64_t i = 0; i < iv.mips[m].size; ++i) sink += iv.pixels[iv.mips[m].offset + i];
            }
        } else if (k == 2 && kly_cooked_audio_view(b, n, &av)) {
            accepted[2]++;
            if (av.info->encoding == KLY_AUDIO_PCM_S16) {
                KLY_EXPECT_EQ_U64(av.data_size, av.info->frame_count * av.info->channels * 2);
                const int16_t *s = (const int16_t *)av.data;
                for (uint64_t i = 0; i < av.info->frame_count * av.info->channels; ++i) sink += (uint16_t)s[i];
            }
        }
        kly_free(b);
    }
    /* Most mutations hit bytes the readers don't check (payload): some must pass. */
    KLY_EXPECT(accepted[0] > 0 && accepted[1] > 0 && accepted[2] > 0);
    (void)sink;
    kly_vec_free(&model.bytes);
    kly_vec_free(&image.bytes);
    kly_vec_free(&audio.bytes);
}

KLY_TEST(import_gltf_buffer_edit_triggers_recook) {
    new_project("bin_edit");
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, -1, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GModel m = { &mesh, 1, NULL, 0, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "box", &m));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = g_proj });
    kly_assets_poll(db);
    KlyAssetEvent ev;
    while (kly_assets_next_event(db, &ev)) {}
    uint64_t box = kly_assets_find(db, "box.gltf");

    /* Rewrite only the .bin with a scaled cube (the .gltf text changes
     * too, since min/max are in it; restore the old JSON afterwards). */
    char gp[1024];
    snprintf(gp, sizeof gp, "%s/box.gltf", assets_dir());
    size_t n;
    char *json = kly_fs_read(gp, &n);
    float big[24 * 3];
    for (int i = 0; i < 72; ++i) big[i] = fx_cube_pos[i] * 2.0f;
    prim.pos = big;
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "box", &m));
    kly_fs_write(gp, json, n);
    kly_free(json);
    /* Grow the .bin by a few bytes (allowed: byteLength is a minimum) so
     * the edit is visible even when the filesystem's mtime granularity is
     * coarser than this test. */
    char bp[1024];
    snprintf(bp, sizeof bp, "%s/box.bin", assets_dir());
    char *bin = kly_fs_read(bp, &n);
    char *grown = (char *)kly_calloc(n + 4, 1);
    memcpy(grown, bin, n);
    kly_fs_write(bp, grown, n + 4);
    kly_free(grown);
    kly_free(bin);

    kly_assets_poll(db);
    bool changed = false, cooked = false;
    while (kly_assets_next_event(db, &ev)) {
        changed |= ev.type == KLY_ASSET_CHANGED && ev.ref == box;
        cooked |= ev.type == KLY_ASSET_COOKED && ev.ref == box;
    }
    KLY_EXPECT(changed && cooked);
    KlyMappedFile f;
    KLY_REQUIRE(kly_assets_map(db, box, &f));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(f.data, f.size, &v));
    KLY_EXPECT_NEAR(v.submeshes[0].aabb_max[0], 2.0, 0);
    kly_cooked_unmap(&f);
    kly_assets_close(db);
}

/* World-shift morph pairs: "Ruin" and "Ruin_spirit" match vertex for
 * vertex and pair both ways; "Bad" names a mesh of another shape and
 * "Lost" a mesh that doesn't exist, and both are dropped with warnings. */
KLY_TEST(import_gltf_morph_pairs) {
    new_project("morph");
    static const float tri_a[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    static const float tri_b[9] = { 0, 0, 1, 2, 0, 1, 0, 3, 1 };
    static const float quad[12] = { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
    static const uint32_t qidx[6] = { 0, 1, 2, 0, 2, 3 };
    GPrim pa = { tri_a, NULL, NULL, 3, NULL, 0, -1, NULL, NULL, NULL };
    GPrim pb = { tri_b, NULL, NULL, 3, NULL, 0, -1, NULL, NULL, NULL };
    GPrim pq = { quad, NULL, NULL, 4, qidx, 6, -1, NULL, NULL, NULL };
    GMesh meshes[5] = {
        { "Ruin", &pa, 1, "{\"kly_morph_pair\": \"Ruin_spirit\"}" },
        { "Ruin_spirit", &pb, 1, NULL },
        { "Bad", &pa, 1, "{\"kly_morph_pair\": \"Quad\"}" },
        { "Quad", &pq, 1, NULL },
        { "Lost", &pa, 1, "{\"kly_morph_pair\": \"Nowhere\"}" },
    };
    GModel m = { meshes, 5, NULL, 0, NULL, 0 };
    KLY_REQUIRE(fx_write_gltf(assets_dir(), "ruins", &m));
    Cooked c;
    KLY_REQUIRE(cook_one(&c, "ruins.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_REQUIRE(v.morph_pairs != NULL);
    KLY_EXPECT_EQ_INT(v.morph_pairs[0], 1);
    KLY_EXPECT_EQ_INT(v.morph_pairs[1], 0);
    KLY_EXPECT_EQ_INT(v.morph_pairs[2], UINT32_MAX);
    KLY_EXPECT_EQ_INT(v.morph_pairs[3], UINT32_MAX);
    KLY_EXPECT_EQ_INT(v.morph_pairs[4], UINT32_MAX);
    KLY_EXPECT(c.info.warnings >= 2);
    cooked_done(&c);
}

/* A second UV set, vertex colours and a material naming a shader-graph
 * material (format version 3): imported, kept through the optimiser's
 * vertex remap, backfilled for primitives without them, and checked by
 * the reader (section sizes must match the vertices / materials). */
KLY_TEST(import_gltf_uv1_colors_and_material_kmat) {
    new_project("uv1");
    char p[1024];
    snprintf(p, sizeof p, "%s/mats", assets_dir());
    kly_fs_mkdirs(p);
    snprintf(p, sizeof p, "%s/mats/water.kmat", assets_dir());
    const char *kmat = "material version=1 shader=0 {\n}\n";
    kly_fs_write(p, kmat, strlen(kmat));
    static const float pos[12] = { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
    static const float uv[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
    static const float uv1[8] = { 0.5f, 0.25f, 0.75f, 0.25f, 0.75f, 0.5f, 0.5f, 0.5f };
    static const uint8_t col[16] = { 255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 0, 255, 255, 255, 255 };
    static const uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    static const float tri[9] = { 0, 0, 2, 1, 0, 2, 0, 1, 2 };
    GPrim plain = { tri, NULL, NULL, 3, NULL, 0, 1, NULL, NULL, NULL };
    GPrim quad = { pos, NULL, uv, 4, idx, 6, 0, NULL, NULL, NULL, uv1, col };
    GPrim prims[2] = { plain, quad }; /* the plain one first: backfilled */
    GMesh mesh = { "Pond", prims, 2, NULL };
    GMat mats[2] = { { "Water", { 1, 1, 1, 1 }, 0, 0.1f, NULL, "{\"kly_material\": \"../mats/water.kmat\"}", 0 },
                     { "Rock", { 1, 1, 1, 1 }, 0, 1, NULL, NULL, 0 } };
    GModel m = { &mesh, 1, mats, 2, NULL, 0 };
    snprintf(p, sizeof p, "%s/models", assets_dir());
    kly_fs_mkdirs(p);
    KLY_REQUIRE(fx_write_gltf(p, "pond", &m));
    Cooked c;
    KLY_REQUIRE(cook_one(&c, "models/pond.gltf"));
    KlyModelView v;
    KLY_REQUIRE(kly_cooked_model_view(c.file.data, c.file.size, &v));
    KLY_EXPECT_EQ_INT(v.header->version, KLY_COOKED_MODEL_VERSION);
    KLY_REQUIRE(v.uv1 != NULL && v.colors != NULL && v.material_kmat != NULL);
    KLY_EXPECT_EQ_U64(v.material_kmat[0], kly_assets_find(c.db, "mats/water.kmat"));
    KLY_EXPECT(v.material_kmat[0] != 0);
    KLY_EXPECT_EQ_U64(v.material_kmat[1], 0);
    KLY_REQUIRE(v.submesh_count == 2);
    const KlyCookedSubmesh *sp = &v.submeshes[0], *sq = &v.submeshes[1];
    KLY_EXPECT(!(sp->flags & KLY_SUBMESH_HAS_UV1) && !(sp->flags & KLY_SUBMESH_HAS_COLOR));
    KLY_EXPECT((sq->flags & KLY_SUBMESH_HAS_UV1) && (sq->flags & KLY_SUBMESH_HAS_COLOR));
    /* backfill: the plain triangle is white with its first UV set */
    for (uint32_t i = 0; i < sp->vertex_count; i++) {
        uint32_t vi = sp->base_vertex + i;
        for (int k = 0; k < 4; k++) KLY_EXPECT_NEAR(v.colors[vi * 4 + k], 1, 0);
        KLY_EXPECT_NEAR(v.uv1[vi * 2], v.vertices[vi].uv[0], 0);
    }
    /* the quad: each vertex keeps its own UV1 and colour after the remap
     * (matched by position) */
    uint32_t matched = 0;
    for (uint32_t i = 0; i < sq->vertex_count; i++) {
        uint32_t vi = sq->base_vertex + i;
        for (uint32_t s = 0; s < 4; s++) {
            if (v.vertices[vi].position[0] != pos[s * 3] || v.vertices[vi].position[1] != pos[s * 3 + 1]) continue;
            KLY_EXPECT_NEAR(v.uv1[vi * 2], uv1[s * 2], 0);
            KLY_EXPECT_NEAR(v.uv1[vi * 2 + 1], uv1[s * 2 + 1], 0);
            for (int k = 0; k < 4; k++) KLY_EXPECT_NEAR(v.colors[vi * 4 + k], col[s * 4 + k] / 255.0f, 1e-6);
            matched++;
        }
    }
    KLY_EXPECT_EQ_INT(matched, 4);
    /* the reader rejects a colour section one vertex short */
    {
        CookWriter w;
        CookOutput o = { 0 };
        cw_init(&w, KLY_COOKED_MODEL, 7, 9);
        KlyCookedVertex vtx[3] = { 0 };
        float c3[8] = { 0 };
        cw_section(&w, KLY_FOURCC('V', 'E', 'R', 'T'), 3, vtx, sizeof vtx);
        cw_section(&w, KLY_FOURCC('C', 'O', 'L', 'R'), 2, c3, sizeof c3);
        cw_finish(&w, &o);
        cw_free(&w);
        KlyModelView bad;
        KLY_EXPECT(!kly_cooked_model_view(o.bytes.data, o.bytes.len, &bad));
        kly_vec_free(&o.bytes);
    }
    cooked_done(&c);
}
