/* Built-in models (kly/assets.h, "built-in models"): the grey-box shapes
 * are valid cooked models of the documented sizes, closed where they
 * should be, with unit normals and tangents and outward triangles, made
 * the same every time; the asset database resolves them by GUID with no
 * file (in a project and in a cooked build, whose index lists nothing for
 * them); the renderer's UVs follow an instance's scale. */
#include "kly_test.h"
#include "assets/assets_internal.h"
#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/kdl.h"

#include <stdlib.h>

typedef struct ShapeSpec {
    KlyBuiltinShape shape;
    uint64_t guid;
    const char *name;
    float lo[3], hi[3];
    bool closed;
} ShapeSpec;

static const ShapeSpec g_specs[] = {
    { KLY_BUILTIN_CUBE, KLY_BUILTIN_MODEL_CUBE, "Cube", { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }, true },
    { KLY_BUILTIN_SPHERE, KLY_BUILTIN_MODEL_SPHERE, "Sphere", { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }, true },
    { KLY_BUILTIN_CYLINDER, KLY_BUILTIN_MODEL_CYLINDER, "Cylinder", { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }, true },
    { KLY_BUILTIN_CAPSULE, KLY_BUILTIN_MODEL_CAPSULE, "Capsule", { -0.5f, -1.0f, -0.5f }, { 0.5f, 1.0f, 0.5f }, true },
    { KLY_BUILTIN_PLANE, KLY_BUILTIN_MODEL_PLANE, "Plane", { -0.5f, 0.0f, -0.5f }, { 0.5f, 0.0f, 0.5f }, false },
    { KLY_BUILTIN_RAMP, KLY_BUILTIN_MODEL_RAMP, "Ramp", { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }, true },
};

static KlyVec3 pos_of(const KlyModelView *v, uint32_t i) {
    return kly_v3(v->vertices[i].position[0], v->vertices[i].position[1], v->vertices[i].position[2]);
}

/* Welded vertex id: positions equal to 1e-5 m share one. */
static uint32_t weld(const KlyModelView *v, uint32_t i) {
    KlyVec3 p = pos_of(v, i);
    for (uint32_t k = 0; k < i; k++)
        if (kly_v3_dist(pos_of(v, k), p) < 1e-5f) return k;
    return i;
}

/* Every directed edge of the welded mesh once, and its reverse once:
 * closed and consistently wound. */
static bool closed_mesh(const KlyModelView *v) {
    uint32_t n = v->index_count;
    uint32_t *w = kly_alloc(sizeof(uint32_t) * (n ? n : 1));
    for (uint32_t i = 0; i < n; i++) w[i] = weld(v, v->indices[i]);
    bool ok = true;
    for (uint32_t t = 0; t < n && ok; t += 3)
        for (int e = 0; e < 3 && ok; e++) {
            uint32_t a = w[t + e], b = w[t + (e + 1) % 3];
            uint32_t same = 0, back = 0;
            for (uint32_t u = 0; u < n; u += 3)
                for (int f = 0; f < 3; f++) {
                    uint32_t c = w[u + f], d = w[u + (f + 1) % 3];
                    same += c == a && d == b;
                    back += c == b && d == a;
                }
            if (same != 1 || back != 1) {
                fprintf(stderr, "    edge %u-%u: %u same way, %u back\n", a, b, same, back);
                ok = false;
            }
        }
    kly_free(w);
    return ok;
}

KLY_TEST(builtin_shapes_are_valid_models_of_the_documented_sizes) {
    for (size_t s = 0; s < KLY_ARRAY_COUNT(g_specs); s++) {
        const ShapeSpec *sp = &g_specs[s];
        KLY_EXPECT_EQ_U64(kly_builtin_model(sp->shape), sp->guid);
        KLY_EXPECT_EQ_INT(kly_builtin_model_shape(sp->guid), sp->shape);
        KLY_EXPECT_STR(kly_builtin_shape_name(sp->shape), sp->name);
        const void *data;
        size_t size;
        KLY_REQUIRE(kly_builtin_asset_data(sp->guid, &data, &size));
        KlyModelView v;
        KLY_REQUIRE(kly_cooked_model_view(data, size, &v));
        KLY_EXPECT_EQ_U64(v.header->source_guid, sp->guid);
        KLY_EXPECT(v.header->cook_key != 0);
        KLY_EXPECT_EQ_INT(v.mesh_count, 1);
        KLY_EXPECT_EQ_INT(v.submesh_count, 1);
        KLY_EXPECT_EQ_INT(v.material_count, 1);
        KLY_EXPECT_EQ_INT(v.node_count, 1);
        KLY_EXPECT_STR(kly_cooked_str(&v, v.meshes[0].name), sp->name);
        KLY_EXPECT_EQ_U64(v.materials[0].base_color_tex.image_guid, KLY_BUILTIN_IMAGE_GRID);
        KLY_EXPECT(v.index_count % 3 == 0 && v.index_count >= 3);
        KLY_EXPECT_EQ_INT(v.submeshes[0].index_count, v.index_count);
        KLY_EXPECT_EQ_INT(v.submeshes[0].vertex_count, v.vertex_count);
        KLY_EXPECT(v.skin == NULL && v.portal_count == 0 && v.anim_count == 0);
        /* bounds */
        KlyAabb b;
        KLY_REQUIRE(kly_cooked_mesh_bounds(&v, 0, &b));
        const float *lo = &b.min.x, *hi = &b.max.x;
        for (int k = 0; k < 3; k++) {
            KLY_EXPECT_NEAR(lo[k], sp->lo[k], 1e-5);
            KLY_EXPECT_NEAR(hi[k], sp->hi[k], 1e-5);
        }
        /* unit normals, unit tangents across them, signed handedness */
        uint32_t bad = 0;
        for (uint32_t i = 0; i < v.vertex_count; i++) {
            const KlyCookedVertex *cv = &v.vertices[i];
            KlyVec3 n = kly_v3(cv->normal[0], cv->normal[1], cv->normal[2]);
            KlyVec3 t = kly_v3(cv->tangent[0], cv->tangent[1], cv->tangent[2]);
            bad += fabsf(kly_v3_len(n) - 1.0f) > 1e-4f || fabsf(kly_v3_len(t) - 1.0f) > 1e-4f ||
                   fabsf(kly_v3_dot(n, t)) > 1e-4f || fabsf(fabsf(cv->tangent[3]) - 1.0f) > 0.0f ||
                   !isfinite(cv->uv[0]) || !isfinite(cv->uv[1]);
        }
        KLY_EXPECT_EQ_INT(bad, 0);
        /* triangles: not degenerate, facing along their normals and away
         * from the inside (every shape is convex) */
        KlyVec3 centre = kly_v3(0, 0, 0); /* inside: the mean of the vertices */
        for (uint32_t i = 0; i < v.vertex_count; i++) centre = kly_v3_add(centre, pos_of(&v, i));
        centre = kly_v3_scale(centre, 1.0f / (float)v.vertex_count);
        uint32_t flat = 0, inward = 0;
        for (uint32_t t = 0; t < v.index_count; t += 3) {
            KlyVec3 a = pos_of(&v, v.indices[t]), bb = pos_of(&v, v.indices[t + 1]), c = pos_of(&v, v.indices[t + 2]);
            KlyVec3 cr = kly_v3_cross(kly_v3_sub(bb, a), kly_v3_sub(c, a));
            const float *na = v.vertices[v.indices[t]].normal;
            flat += kly_v3_len(cr) < 1e-7f;
            KlyVec3 centroid = kly_v3_scale(kly_v3_add(kly_v3_add(a, bb), c), 1.0f / 3.0f);
            inward += kly_v3_dot(cr, kly_v3(na[0], na[1], na[2])) <= 0 ||
                      (sp->closed && kly_v3_dot(cr, kly_v3_sub(centroid, centre)) <= 0);
        }
        KLY_EXPECT_EQ_INT(flat, 0);
        KLY_EXPECT_EQ_INT(inward, 0);
        if (sp->closed) KLY_EXPECT(closed_mesh(&v));
        /* the collision triangles physics uses are the same triangles */
        KlyModelPoints pts = { 0 };
        KlyModelIndices idx = { 0 };
        kly_cooked_model_triangles(&v, kly_mat4_identity(), false, &pts, &idx);
        KLY_EXPECT_EQ_INT(idx.len, v.index_count);
        kly_vec_free(&pts);
        kly_vec_free(&idx);
    }
    /* the plane faces up */
    const void *data;
    size_t size;
    KlyModelView pv;
    KLY_REQUIRE(kly_builtin_asset_data(KLY_BUILTIN_MODEL_PLANE, &data, &size) && kly_cooked_model_view(data, size, &pv));
    for (uint32_t i = 0; i < pv.vertex_count; i++) KLY_EXPECT_NEAR(pv.vertices[i].normal[1], 1.0, 0.0);
    /* the cube's faces are 1 m of UV, from a corner */
    KLY_REQUIRE(kly_builtin_asset_data(KLY_BUILTIN_MODEL_CUBE, &data, &size) && kly_cooked_model_view(data, size, &pv));
    for (uint32_t i = 0; i < pv.vertex_count; i++) {
        KLY_EXPECT(pv.vertices[i].uv[0] == 0.0f || pv.vertices[i].uv[0] == 1.0f);
        KLY_EXPECT(pv.vertices[i].uv[1] == 0.0f || pv.vertices[i].uv[1] == 1.0f);
    }
    /* nothing else in the range resolves */
    KLY_EXPECT(!kly_builtin_asset_data(KLY_BUILTIN_GUID_BASE + 0x40, &data, &size));
    KLY_EXPECT(!kly_builtin_asset_data(0, &data, &size));
    KLY_EXPECT(kly_builtin_guid(KLY_BUILTIN_GUID_BASE + 0x40));
    KLY_EXPECT(!kly_builtin_guid(KLY_BUILTIN_GUID_BASE));
    KLY_EXPECT_EQ_INT(kly_builtin_model_shape(KLY_BUILTIN_IMAGE_GRID), KLY_BUILTIN_NONE);
}

KLY_TEST(builtin_shapes_are_made_the_same_every_time) {
    uint64_t guids[KLY_BUILTIN_SHAPE_COUNT];
    uint32_t n = 0;
    for (uint32_t s = KLY_BUILTIN_CUBE; s < KLY_BUILTIN_SHAPE_COUNT; s++) guids[n++] = kly_builtin_model((KlyBuiltinShape)s);
    guids[n++] = KLY_BUILTIN_IMAGE_GRID;
    for (uint32_t i = 0; i < n; i++) {
        const void *kept;
        size_t kept_size, size;
        KLY_REQUIRE(kly_builtin_asset_data(guids[i], &kept, &kept_size));
        void *again = builtin_generate(guids[i], &size);
        KLY_REQUIRE(again != NULL);
        KLY_EXPECT_EQ_U64(size, kept_size);
        KLY_EXPECT(size == kept_size && memcmp(again, kept, size) == 0);
        free(again);
        /* the same pointer every time: process-lifetime bytes */
        const void *third;
        KLY_EXPECT(kly_builtin_asset_data(guids[i], &third, &size) && third == kept);
    }
}

KLY_TEST(builtin_grid_image_is_a_full_mip_chain) {
    const void *data;
    size_t size;
    KlyImageView iv;
    KLY_REQUIRE(kly_builtin_asset_data(KLY_BUILTIN_IMAGE_GRID, &data, &size));
    KLY_REQUIRE(kly_cooked_image_view(data, size, &iv));
    KLY_EXPECT_EQ_INT(iv.info->format, KLY_PIXEL_RGBA8_SRGB);
    KLY_EXPECT_EQ_INT(iv.info->width, iv.info->height);
    uint32_t chain = 1;
    for (uint32_t s = iv.info->width; s > 1; s >>= 1) chain++;
    KLY_EXPECT_EQ_INT(iv.info->mip_count, chain);
    /* grey: the line darker than the cells */
    const uint8_t *p = iv.pixels + iv.mips[0].offset;
    uint32_t w = iv.info->width;
    KLY_EXPECT(p[0] == p[1] && p[1] == p[2] && p[3] == 255);
    const uint8_t *mid = p + ((w / 4) * w + w / 4) * 4;
    KLY_EXPECT(mid[0] > p[0]);
}

static char g_proj[512];

static const char *new_project(const char *name) {
    snprintf(g_proj, sizeof g_proj, "%s/%s", kly_test_tmpdir(), name);
    kly_fs_remove_tree(g_proj);
    char assets[600];
    snprintf(assets, sizeof assets, "%s/assets", g_proj);
    kly_fs_mkdirs(assets);
    return g_proj;
}

/* What the database says about built-in GUIDs, opened either way. */
static void expect_builtins(const KlyAssetDb *db) {
    for (size_t s = 0; s < KLY_ARRAY_COUNT(g_specs); s++) {
        uint64_t g = g_specs[s].guid;
        KLY_EXPECT_EQ_U64(kly_assets_by_guid(db, g), g);
        KlyAssetInfo info;
        KLY_REQUIRE(kly_assets_info(db, g, &info));
        KLY_EXPECT_EQ_U64(info.ref, g);
        KLY_EXPECT_EQ_INT(info.type, KLY_ASSET_MODEL);
        KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);
        KLY_EXPECT(info.cook_key != 0 && info.error == NULL);
        char want[64];
        snprintf(want, sizeof want, "Built-in: %s", g_specs[s].name);
        KLY_EXPECT_STR(info.path, want);
        KlyStrBuf sb = { 0 };
        KLY_EXPECT(!kly_assets_cooked_path(db, g, &sb)); /* no file */
        kly_sb_free(&sb);
        KlyMappedFile f;
        KLY_REQUIRE(kly_assets_map(db, g, &f));
        KlyModelView v;
        KLY_EXPECT(kly_cooked_model_view(f.data, f.size, &v));
        KLY_EXPECT_EQ_U64(v.header->cook_key, info.cook_key);
        kly_cooked_unmap(&f); /* a no-op for generated bytes */
        KLY_EXPECT(f.data == NULL);
        KLY_EXPECT(kly_assets_map(db, g, &f));
        kly_cooked_unmap(&f);
        KLY_EXPECT(kly_assets_settings(db, g) == NULL);
    }
    KlyAssetInfo gi;
    KLY_EXPECT(kly_assets_info(db, KLY_BUILTIN_IMAGE_GRID, &gi) && gi.type == KLY_ASSET_IMAGE);
    KLY_EXPECT(!kly_assets_by_guid(db, KLY_BUILTIN_GUID_BASE + 0x41));
    /* never listed: they are no files of the project */
    for (uint32_t i = 0; i < kly_assets_count(db); i++) {
        KlyAssetInfo info;
        KLY_EXPECT(kly_assets_at(db, i, &info) && !kly_builtin_guid(info.ref));
    }
}

KLY_TEST(builtin_shapes_resolve_in_a_project_without_files) {
    const char *proj = new_project("builtin_db");
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj });
    KLY_REQUIRE(db != NULL);
    KLY_EXPECT_EQ_INT(kly_assets_count(db), 0);
    expect_builtins(db);
    KLY_EXPECT(!kly_assets_reimport(db, KLY_BUILTIN_MODEL_CUBE));
    KLY_EXPECT(!kly_assets_set_setting(db, KLY_BUILTIN_MODEL_CUBE, "optimize", kly_kdl_bool(false)));
    kly_assets_close(db);
    /* and without a database at all */
    KlyMappedFile f;
    KLY_EXPECT(kly_assets_map(NULL, KLY_BUILTIN_MODEL_RAMP, &f));
    kly_cooked_unmap(&f);
    KLY_EXPECT(!kly_assets_map(NULL, 0x1234, &f));
}

static bool dir_has_builtin_file(const char *dir) {
    KlyPathList names = { 0 };
    bool found = false;
    if (kly_fs_list(dir, &names))
        kly_vec_foreach(char *, n, &names) found |= strncmp(*n, "6b6c796275696c", 14) == 0;
    kly_fs_list_free(&names);
    return found;
}

KLY_TEST(builtin_shapes_resolve_in_a_cooked_build_that_ships_no_file_for_them) {
    const char *proj = new_project("builtin_cooked");
    char p[700];
    snprintf(p, sizeof p, "%s/assets/notes.txt", proj);
    KLY_REQUIRE(kly_fs_write(p, "hello", 5));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj });
    KLY_REQUIRE(db != NULL);
    kly_assets_cook(db);
    kly_assets_wait(db);
    char index[700];
    snprintf(index, sizeof index, "%s/build.kidx", proj);
    KlyStrBuf err = { 0 };
    KLY_EXPECT(kly_assets_write_index(db, index, NULL, NULL, &err));
    kly_sb_free(&err);
    char cooked[700];
    snprintf(cooked, sizeof cooked, "%s", kly_assets_cooked_dir(db));
    kly_assets_close(db);
    /* the index names no built-in, and no cooked file is one */
    size_t n = 0;
    char *text = kly_fs_read(index, &n);
    KLY_REQUIRE(text != NULL);
    char cube[32];
    snprintf(cube, sizeof cube, "0x%016llx", (unsigned long long)KLY_BUILTIN_MODEL_CUBE);
    KLY_EXPECT(strstr(text, cube) == NULL && strstr(text, "6b6c796275696c") == NULL);
    kly_free(text);
    KLY_EXPECT(!dir_has_builtin_file(cooked));
    /* a build opened from the index still has every built-in */
    KlyAssetDb *built = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = proj, .index_path = index, .cooked_dir = cooked });
    KLY_REQUIRE(built != NULL);
    KLY_EXPECT(kly_assets_indexed(built));
    expect_builtins(built);
    kly_assets_close(built);
}

KLY_TEST(builtin_uvs_follow_the_instance_scale) {
    const void *data;
    size_t size;
    KlyModelView v;
    KLY_REQUIRE(kly_builtin_asset_data(KLY_BUILTIN_MODEL_CUBE, &data, &size) && kly_cooked_model_view(data, size, &v));
    /* a 4 x 1 x 4 cube: its top 4 x 4 units, its sides 4 x 1 */
    float top_max[2] = { 0, 0 }, side_max[2] = { 0, 0 };
    for (uint32_t i = 0; i < v.vertex_count; i++) {
        KlyVec2 uv = kly_builtin_model_uv(KLY_BUILTIN_MODEL_CUBE, &v.vertices[i], kly_v3(4, 1, 4));
        float *m = fabsf(v.vertices[i].normal[1]) > 0.5f ? top_max : side_max;
        m[0] = fmaxf(m[0], uv.x);
        m[1] = fmaxf(m[1], uv.y);
    }
    KLY_EXPECT_NEAR(top_max[0], 4.0, 1e-5);
    KLY_EXPECT_NEAR(top_max[1], 4.0, 1e-5);
    KLY_EXPECT_NEAR(side_max[0], 4.0, 1e-5);
    KLY_EXPECT_NEAR(side_max[1], 1.0, 1e-5);
    /* unscaled: the vertex's own UVs; a negative scale mirrors, never negates */
    for (uint32_t i = 0; i < v.vertex_count; i++) {
        KlyVec2 a = kly_builtin_model_uv(KLY_BUILTIN_MODEL_CUBE, &v.vertices[i], kly_v3(1, 1, 1));
        KlyVec2 b = kly_builtin_model_uv(KLY_BUILTIN_MODEL_CUBE, &v.vertices[i], kly_v3(-1, 1, 1));
        KLY_EXPECT(a.x == v.vertices[i].uv[0] && a.y == v.vertices[i].uv[1]);
        KLY_EXPECT(b.x == a.x && b.y == a.y);
    }
    /* the ramp's slope is sqrt(2) m long: scaled 1 x 2 x 2, 2 sqrt(2) */
    KLY_REQUIRE(kly_builtin_asset_data(KLY_BUILTIN_MODEL_RAMP, &data, &size) && kly_cooked_model_view(data, size, &v));
    float slope = 0;
    for (uint32_t i = 0; i < v.vertex_count; i++)
        if (v.vertices[i].normal[1] > 0.5f)
            slope = fmaxf(slope, kly_builtin_model_uv(KLY_BUILTIN_MODEL_RAMP, &v.vertices[i], kly_v3(1, 2, 2)).y);
    KLY_EXPECT_NEAR(slope, 2.0 * sqrt(2.0), 1e-4);
    /* a sphere twice the size: twice the UVs */
    KLY_REQUIRE(kly_builtin_asset_data(KLY_BUILTIN_MODEL_SPHERE, &data, &size) && kly_cooked_model_view(data, size, &v));
    for (uint32_t i = 0; i < v.vertex_count; i += 7) {
        KlyVec2 uv = kly_builtin_model_uv(KLY_BUILTIN_MODEL_SPHERE, &v.vertices[i], kly_v3(2, 2, 2));
        KLY_EXPECT_NEAR(uv.x, v.vertices[i].uv[0] * 2.0f, 1e-5);
        KLY_EXPECT_NEAR(uv.y, v.vertices[i].uv[1] * 2.0f, 1e-5);
    }
    /* any other model keeps its UVs */
    KlyVec2 o = kly_builtin_model_uv(0x1234, &v.vertices[1], kly_v3(3, 3, 3));
    KLY_EXPECT(o.x == v.vertices[1].uv[0] && o.y == v.vertices[1].uv[1]);
}
