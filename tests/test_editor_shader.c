/* The editor's shader graph tools, headless: a new shader graph edited
 * through the Graph panel's graph, live compiles pushed into the viewport
 * (a placed cube changes colour without saving), node previews, the
 * material preview, error badges from Slang on the node they come from,
 * undo through the graph's stack, materials (.kmat) created, assigned in
 * the inspector's field and by dropping on the viewport (undoable), and
 * saving (the database recooks the graph with SPIR-V).
 *
 * Screenshots: $KLY_EDITOR_SCREENSHOTS (see test_editor_util.h). GPU parts
 * skip without a device, compiles without slangc. */
#include "editor/ed_internal.h"
#include "fixtures/asset_fixtures.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/editor_ext.h"
#include "kly/editor_shader.h"
#include "kly/editor_undo.h"
#include "kly/material.h"
#include "kly/runtime.h"
#include "kly/rhi.h"
#include "test_editor_util.h"

static bool have_slangc(void) {
    const char *s = getenv("KLY_SLANGC");
    if (!s || !kly_fs_exists(s)) {
        static bool noted;
        if (!noted) fprintf(stderr, "    note: no slangc (KLY_SLANGC), shader compiles skipped\n");
        noted = true;
        return false;
    }
    return true;
}

static void write_cube(const char *dir, const char *stem) {
    GPrim prim = { fx_cube_pos, fx_cube_nrm, fx_cube_uv, 24, fx_cube_idx, 36, 0, NULL, NULL, NULL };
    GMesh mesh = { "Cube", &prim, 1, NULL };
    GMat mat = { "Paint", { 0.8f, 0.8f, 0.8f, 1 }, 0.0f, 0.8f, NULL, NULL, 0 };
    GNode node = { "Root", 0, { 0 }, 0, { 0, 0, 0 }, NULL };
    GModel m = { &mesh, 1, &mat, 1, &node, 1 };
    KLY_CHECK(fx_write_gltf(dir, stem, &m));
}

/* Pixels in a rectangle of nearly one pure channel (0 r, 1 g, 2 b): the
 * UI's orange accent doesn't count as red. */
static uint32_t dominant(const EdT *t, KlyEditorRect r, int ch) {
    uint32_t n = 0;
    if (!t->px) return 0;
    for (int y = (int)r.y; y < (int)(r.y + r.h) && y < (int)t->h; y++)
        for (int x = (int)r.x; x < (int)(r.x + r.w) && x < (int)t->w; x++) {
            const uint8_t *p = &t->px[((size_t)y * t->w + (size_t)x) * 4];
            int c = p[ch], o1 = p[(ch + 1) % 3], o2 = p[(ch + 2) % 3];
            if (c > 90 && o1 < c / 2 && o2 < c / 2) n++;
        }
    return n;
}

static KlyGraphId node_of(KlyGraph *g, const char *type) {
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++)
        if (strcmp(kly_graph_node_at(g, i).type, type) == 0) return kly_graph_node_at(g, i).id;
    return 0;
}

static void settle(EdT *t) {
    kly_editor_shader_graph_wait(t->ed);
    edt_frames(t, 6);
}

KLY_TEST(editor_shader_graph_end_to_end) {
    EdT t;
    edt_init(&t, "shader_graph", 1400, 860, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Shaders", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    snprintf(dir, sizeof dir, "%s/assets", kly_editor_project_root(t.ed));
    write_cube(dir, "cube");
    kly_editor_assets_wait(t.ed);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    KlyAssetRef cube = kly_assets_find(db, "cube.gltf");
    KLY_REQUIRE(cube);

    /* a new graph: PBR output fed by a colour parameter */
    KLY_REQUIRE(kly_editor_shader_graph_new(t.ed, "materials/glow.kgraph"));
    kly_editor_show_panel(t.ed, "Shader Graph", true);
    edt_frames(&t, 4);
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(g && strcmp(kly_graph_type_name(kly_graph_get_type(g)), KLY_SHADER_GRAPH_TYPE) == 0);
    KlyEditorShaderStatus st = kly_editor_shader_graph_status(t.ed);
    KLY_EXPECT(st.open && st.generated);
    KLY_EXPECT_EQ_INT(st.params, 1);
    /* emissive from noise over the UVs: previewable nodes */
    KlyGraphId uv = kly_graph_add_node(g, "input.uv", kly_v2(0, 200));
    KlyGraphId noise = kly_graph_add_node(g, "noise.gradient", kly_v2(200, 200));
    KlyGraphId out = node_of(g, "output.pbr");
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, uv, "uv", noise, "uv", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, noise, "out", out, "occlusion", NULL), KLY_GRAPH_CONNECTED);
    edt_frames(&t, 6);
    st = kly_editor_shader_graph_status(t.ed);
    KLY_EXPECT(st.generated);
    KLY_EXPECT(st.source && strstr(st.source, "sg_gradient_noise"));
    /* node previews are drawn under previewable nodes */
    kly_editor_show_panel(t.ed, "Graph", true);
    edt_frames(&t, 4);
    char an[64];
    snprintf(an, sizeof an, "graph.preview.%u", noise);
    if (t.rhi) KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    bool slangc = have_slangc();
    if (slangc) KLY_EXPECT(kly_editor_shader_graph_compile(t.ed));
    settle(&t);
    edt_shot(&t, "shader_graph_editor");
    if (t.rhi && slangc) KLY_EXPECT(kly_editor_ui_find(t.ed, "shader.preview", NULL));

    /* a material of the graph on a placed cube */
    uint64_t mat = kly_editor_material_new(t.ed, "materials/glow.kmat");
    KLY_REQUIRE(mat);
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 4);
    KlyEntity e = kly_editor_place_asset(t.ed, cube, kly_v3(8, 1, 8));
    KLY_REQUIRE(e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Viewport", true);
    /* looking at the cube */
    t.ed->vp.cam.pos = kly_v3(8, 2.4f, 12.0f);
    t.ed->vp.cam.yaw = 0.0f;
    t.ed->vp.cam.pitch = -0.3f;
    edt_frames(&t, 6);
    /* dropped onto the viewport: find the cube by sweeping the image */
    KlyEditorRect vr;
    KlyEntity hit = 0;
    if (kly_editor_ui_find(t.ed, "viewport.image", &vr))
        for (float y = vr.y + 10; y < vr.y + vr.h && !hit; y += 12)
            for (float x = vr.x + 10; x < vr.x + vr.w && !hit; x += 12) hit = kly_editor_drop_material(t.ed, x, y, mat);
    if (!hit) KLY_EXPECT(kly_editor_assign_material(t.ed, e, mat));
    else KLY_EXPECT(hit == e);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyStaticMesh)->material, mat);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyStaticMesh)->material, 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_get(ecs, e, KlyStaticMesh)->material, mat);

    /* live: the parameter's default turns the cube red, then blue, without saving */
    if (slangc) {
        KLY_EXPECT(kly_editor_shader_graph_set_param(t.ed, "base_color", (float[]){ 0.9f, 0.05f, 0.05f, 1 }, 4));
        KLY_EXPECT(kly_editor_shader_graph_compile(t.ed));
        settle(&t);
        edt_shot(&t, "shader_graph_live_red");
        uint32_t red = t.px ? dominant(&t, vr, 0) : 0;
        KLY_EXPECT_EQ_INT(kly_editor_shader_graph_status(t.ed).compiled, 1);
        KLY_EXPECT(kly_editor_shader_graph_set_param(t.ed, "base_color", (float[]){ 0.05f, 0.1f, 0.9f, 1 }, 4));
        KLY_EXPECT(kly_editor_shader_graph_compile(t.ed));
        settle(&t);
        edt_shot(&t, "shader_graph_live_blue");
        if (t.px) {
            uint32_t blue = dominant(&t, vr, 2), red2 = dominant(&t, vr, 0);
            if (!(red > 50 && blue > 50 && red2 < red / 4))
                fprintf(stderr, "    viewport: red %u, then blue %u (red %u)\n", red, blue, red2);
            KLY_EXPECT(red > 50);
            KLY_EXPECT(blue > 50);
            KLY_EXPECT(red2 < red / 4);
        }
        /* undo through the graph's own stack */
        KLY_EXPECT(kly_graph_undo(g));
        edt_frames(&t, 4);
    }

    /* a Slang error badges its node; the last good shader stays live */
    KlyGraphId cu = kly_graph_add_node(g, "custom.slang", kly_v2(200, 400));
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, cu, "out", out, "emissive", NULL), KLY_GRAPH_CONNECTED_CONVERTED);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_shader_graph_status(t.ed).generated);
    KLY_EXPECT(kly_editor_save(t.ed));
    kly_editor_show_panel(t.ed, "Graph", true);
    char path[800];
    snprintf(path, sizeof path, "%s/materials/glow.kgraph", dir);
    size_t n = 0;
    char *good = kly_fs_read(path, &n);
    KLY_REQUIRE(good);
    if (slangc) {
        /* the custom node's code with a typo, reopened from disk (its
         * default code isn't saved, so the node gets a props line) */
        const char *at = strstr(good, "\"custom.slang\"");
        KLY_REQUIRE(at);
        const char *eol = strchr(at, '\n');
        KLY_REQUIRE(eol && eol[-1] != '{');
        KlyStrBuf bad = { 0 };
        kly_sb_append(&bad, (KlyStr){ good, (size_t)(eol - good) });
        kly_sb_append_c(&bad, " {\n        props code=\"out = a * missing_b;\"\n    }");
        kly_sb_append_c(&bad, eol);
        KLY_REQUIRE(kly_fs_write(path, bad.data, bad.len));
        kly_sb_free(&bad);
        KLY_REQUIRE(kly_editor_shader_graph_open(t.ed, "materials/glow.kgraph"));
        kly_editor_shader_graph_wait(t.ed); /* compiles queued before (and this one) land first */
        uint32_t compiles = kly_editor_shader_graph_status(t.ed).compiles;
        KLY_EXPECT(!kly_editor_shader_graph_compile(t.ed));
        settle(&t);
        st = kly_editor_shader_graph_status(t.ed);
        KLY_EXPECT(st.errors > 0);
        KLY_EXPECT_EQ_INT(st.compiles, compiles);
        KLY_EXPECT(kly_graph_diag_count(kly_editor_shader_graph_diags(t.ed), 0, cu, KLY_GRAPH_ERROR) > 0);
        snprintf(an, sizeof an, "graph.badge.%u", cu);
        if (t.rhi) KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
        edt_shot(&t, "shader_graph_error_badge");
        /* fixed on disk again: compiles, and the database cooks SPIR-V */
        KLY_REQUIRE(kly_fs_write(path, good, n));
        KLY_REQUIRE(kly_editor_shader_graph_open(t.ed, "materials/glow.kgraph"));
        /* Slang errors from the game's background compile (as the play
         * process reports them) badge the open graph's node until it
         * compiles here */
        {
            KlyEditorShaderStatus gs = kly_editor_shader_graph_status(t.ed);
            KlyGraph *og = kly_editor_open_graph(t.ed);
            KLY_REQUIRE(og && kly_graph_node_count(og));
            KlyGraphDiag d = { .node = kly_graph_node_at(og, 0).id, .severity = KLY_GRAPH_ERROR };
            snprintf(d.msg, sizeof d.msg, "from the game");
            ed_shader_runtime_diags(t.ed, gs.graph, &d, 1);
            edt_frames(&t, 4); /* regenerations keep it */
            uint32_t found = 0;
            kly_vec_foreach(const KlyGraphDiag, x, kly_editor_shader_graph_diags(t.ed)) found += strcmp(x->msg, "from the game") == 0;
            KLY_EXPECT(found >= 1);
        }
        KLY_EXPECT(kly_editor_shader_graph_compile(t.ed));
        {
            edt_frames(&t, 4);
            uint32_t found = 0;
            kly_vec_foreach(const KlyGraphDiag, x, kly_editor_shader_graph_diags(t.ed)) found += strcmp(x->msg, "from the game") == 0;
            KLY_EXPECT_EQ_INT(found, 0); /* compiled here: obsolete */
        }
        kly_editor_assets_poll(t.ed);
        kly_editor_assets_wait(t.ed);
        KlyAssetRef gref = kly_assets_find(db, "materials/glow.kgraph");
        KlyMappedFile f;
        KLY_REQUIRE(kly_assets_map(db, gref, &f));
        const void *pay;
        size_t ps;
        KlyMaterialShaderData sd;
        KLY_REQUIRE(kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &pay, &ps));
        KLY_REQUIRE(kly_material_shader_read(pay, ps, &sd));
        KLY_EXPECT(sd.spirv != NULL);
        kly_material_shader_free(&sd);
        kly_cooked_unmap(&f);
    }
    kly_free(good);
    /* the inspector offers materials for KlyStaticMesh.material */
    kly_editor_show_panel(t.ed, "Shader Graph", false);
    kly_editor_show_panel(t.ed, "Viewport", true);
    kly_editor_show_panel(t.ed, "Inspector", true);
    kly_editor_select(t.ed, e);
    edt_frames(&t, 6);
    edt_shot(&t, "shader_graph_material_inspector");
    edt_fini(&t);
}

/* Nodes the CPU can't evaluate (a derivative, custom code) get swatches
 * rendered on the GPU from their own preview modules, compiled in the
 * background; an edit upstream of one recompiles just that one. The
 * material preview takes any model asset. */
KLY_TEST(editor_shader_graph_gpu_node_previews_and_model_preview) {
    EdT t;
    edt_init(&t, "shader_gpu_previews", 1400, 860, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Previews", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char dir[700];
    snprintf(dir, sizeof dir, "%s/assets", kly_editor_project_root(t.ed));
    write_cube(dir, "cube");
    kly_editor_assets_wait(t.ed);
    KlyAssetRef cube = kly_assets_find(kly_editor_assets(t.ed), "cube.gltf");
    KLY_REQUIRE(cube);
    KLY_REQUIRE(kly_editor_shader_graph_new(t.ed, "materials/pv.kgraph"));
    kly_editor_show_panel(t.ed, "Shader Graph", true);
    edt_frames(&t, 3);
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(g);
    KlyGraphId uv = kly_graph_add_node(g, "input.uv", kly_v2(0, 200));
    KlyGraphId dx = kly_graph_add_node(g, "math.ddx", kly_v2(200, 200));
    KlyGraphId out = node_of(g, "output.pbr");
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, uv, "uv", dx, "in", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, dx, "out", out, "occlusion", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT(!kly_shader_graph_previewable(g, dx)); /* derivatives: no CPU preview */
    KlyShaderGraphOutput pv;
    KLY_EXPECT(kly_shader_graph_preview_generate(g, dx, NULL, &pv));
    KLY_EXPECT(pv.source && strstr(pv.source, "ddx") && pv.data.model == KLY_MATERIAL_MODEL_UNLIT);
    kly_shader_graph_output_free(&pv);
    kly_editor_show_panel(t.ed, "Graph", true);
    edt_frames(&t, 3);
    if (!t.rhi || !have_slangc()) {
        edt_fini(&t);
        return;
    }
    kly_editor_shader_graph_previews_wait(t.ed);
    edt_frames(&t, 1);            /* their zones made (uploading) */
    kly_editor_wait_resident(t.ed); /* deterministic: resident for the next frame */
    for (int f = 0; f < 3; f++) edt_frames(&t, 1); /* rendered (a few a frame, when a frame renders) and drawn */
    KlyEditorShaderStatus st = kly_editor_shader_graph_status(t.ed);
    fprintf(stderr, "    gpu node previews: %u drawn, %u compiling\n", st.gpu_previews, st.gpu_previews_compiling);
    KLY_EXPECT(st.gpu_previews >= 1);
    char an[64];
    snprintf(an, sizeof an, "graph.preview.%u", dx);
    KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    /* more GPU-previewed nodes than the old 16 slots: each gets one (a few
     * render a frame), and the option draws them on the preview's mesh */
    enum { MORE = 20 };
    KlyGraphId more[MORE];
    for (int i = 0; i < MORE; i++) {
        more[i] = kly_graph_add_node(g, i % 2 ? "math.ddx" : "math.ddy", kly_v2(420 + 150.0f * (float)(i % 5), 60 + 130.0f * (float)(i / 5)));
        KLY_EXPECT_EQ_INT(kly_graph_connect(g, uv, "uv", more[i], "in", NULL), KLY_GRAPH_CONNECTED);
    }
    edt_frames(&t, 2);
    kly_editor_shader_graph_previews_wait(t.ed);
    edt_frames(&t, 1);
    kly_editor_wait_resident(t.ed);
    for (int f = 0; f < 8; f++) edt_frames(&t, 1);
    st = kly_editor_shader_graph_status(t.ed);
    fprintf(stderr, "    gpu node previews: %u drawn of %u\n", st.gpu_previews, MORE + 1);
    KLY_EXPECT(st.gpu_previews > 16);
    kly_editor_shader_graph_node_previews_on_mesh(t.ed, true);
    edt_frames(&t, 1);
    kly_editor_wait_resident(t.ed);
    for (int f = 0; f < 8; f++) edt_frames(&t, 1);
    KLY_EXPECT(kly_editor_shader_graph_status(t.ed).gpu_previews > 16);
    edt_shot(&t, "shader_node_previews_on_mesh");
    kly_editor_shader_graph_node_previews_on_mesh(t.ed, false);
    for (int i = 0; i < MORE; i++) kly_graph_remove(g, more[i]);
    edt_frames(&t, 2);
    /* an edit elsewhere (a node not upstream of the derivative) keeps its module */
    kly_graph_add_node(g, "const.float", kly_v2(0, 400));
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(kly_editor_shader_graph_status(t.ed).gpu_previews_compiling, 0);
    /* the material preview on a model asset */
    kly_editor_shader_graph_preview_model(t.ed, cube);
    kly_editor_show_panel(t.ed, "Shader Graph", true);
    KLY_EXPECT(kly_editor_shader_graph_compile(t.ed));
    kly_editor_shader_graph_wait(t.ed);
    edt_frames(&t, 1);
    kly_editor_wait_resident(t.ed); /* the preview's new zone */
    edt_frames(&t, 3);
    KlyEditorRect pr;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "shader.preview", &pr));
    uint32_t lit = 0;
    for (int y = (int)pr.y; y < (int)(pr.y + pr.h) && y < (int)t.h; y++)
        for (int x = (int)pr.x; x < (int)(pr.x + pr.w) && x < (int)t.w; x++) {
            const uint8_t *p = &t.px[((size_t)y * t.w + (size_t)x) * 4];
            lit += abs((int)p[0] - 0x2a) + abs((int)p[1] - 0x2f) + abs((int)p[2] - 0x38) > 40; /* not the clear colour */
        }
    fprintf(stderr, "    model preview: %u pixels of the model\n", lit);
    KLY_EXPECT(lit > 200);
    edt_shot(&t, "shader_model_preview");
    /* a material asset's thumbnail: rendered with its graph's shader */
    uint64_t mat = kly_editor_material_new(t.ed, "materials/pv.kmat");
    KLY_REQUIRE(mat);
    kly_editor_assets_wait(t.ed);
    KlyAssetInfo mi;
    KLY_REQUIRE(kly_assets_info(kly_editor_assets(t.ed), mat, &mi) && mi.cook_key);
    uint64_t thumb = 0;
    for (int f = 0; f < 4 && !thumb; f++) {
        thumb = ed_gpu_thumbnail(t.ed->gpu, mat, mi.cook_key, 3);
        edt_frames(&t, 1);
        kly_editor_wait_resident(t.ed); /* its zone uploads */
    }
    KLY_EXPECT(thumb != 0);
    KLY_EXPECT_EQ_INT(kly_rhi_validation_errors(t.rhi), 0);
    edt_fini(&t);
}
