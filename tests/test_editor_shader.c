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
#include "shader_graph_fixtures.h"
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
    /* they turn with the material preview, a sixteenth of a turn at a time */
    KlyEditorShaderStatus s0 = kly_editor_shader_graph_status(t.ed);
    KLY_EXPECT(s0.node_preview_yaw <= s0.preview_yaw && s0.preview_yaw - s0.node_preview_yaw < 0.3927f + 1e-4f);
    edt_frames(&t, 45);
    KlyEditorShaderStatus s1 = kly_editor_shader_graph_status(t.ed);
    fprintf(stderr, "    node preview view: %.3f -> %.3f (preview %.3f -> %.3f)\n", (double)s0.node_preview_yaw,
            (double)s1.node_preview_yaw, (double)s0.preview_yaw, (double)s1.preview_yaw);
    KLY_EXPECT(s1.node_preview_yaw > s0.node_preview_yaw);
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

static void right_click(EdT *t, const char *label) {
    KlyEditorRect r;
    if (!kly_editor_ui_find(t->ed, label, &r)) {
        fprintf(stderr, "    (no UI anchor '%s')\n", label);
        return;
    }
    float x = r.x + r.w * 0.5f, y = r.y + r.h * 0.5f;
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = x;
    e.motion.y = y;
    kly_editor_feed(t->ed, &e);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_RIGHT;
    d.button.x = x;
    d.button.y = y;
    d.button.clicks = 1;
    kly_editor_feed(t->ed, &d);
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    kly_editor_feed(t->ed, &d);
}

/* A subgraph opened on its own in the Graph panel: double-clicking an
 * instance opens it, its nodes are edited there with the subgraph's own
 * undo stack, previews and error badges show on its nodes, the breadcrumb
 * goes back to the root graph and the instance's context menu opens it
 * again. */
KLY_TEST(editor_graph_panel_opens_subgraphs_on_their_own) {
    EdT t;
    edt_init(&t, "graph_subgraph", 1400, 860, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Subgraphs", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_shader_graph_new(t.ed, "materials/layered.kgraph"));
    kly_editor_show_panel(t.ed, "Graph", true);
    edt_frames(&t, 3);
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(g);
    /* "Speckle": noise over the UVs times the input, and a swizzle with a bad mask */
    KlyGraphId sid = kly_graph_add_subgraph(g, "Speckle");
    KlyGraph *s = kly_graph_subgraph(g, sid);
    char xn[] = "x", yn[] = "y", fn[] = KLY_SG_FLOAT;
    KlyGraphId in = kly_graph_add_node(s, KLY_GRAPH_NODE_INPUT, kly_v2(0, 0));
    kly_graph_set_props(s, in, &(KlyGraphPort){ xn, fn });
    KlyGraphId uv = kly_graph_add_node(s, "input.uv", kly_v2(0, 160));
    KlyGraphId noise = kly_graph_add_node(s, "noise.value", kly_v2(220, 160));
    KlyGraphId mul = kly_graph_add_node(s, "math.multiply", kly_v2(440, 0));
    KlyGraphId out = kly_graph_add_node(s, KLY_GRAPH_NODE_OUTPUT, kly_v2(660, 0));
    kly_graph_set_props(s, out, &(KlyGraphPort){ yn, fn });
    KLY_EXPECT_EQ_INT(kly_graph_connect(s, uv, "uv", noise, "uv", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT(kly_graph_connect(s, in, "value", mul, "a", NULL) <= KLY_GRAPH_CONNECTED_CONVERTED);
    KLY_EXPECT(kly_graph_connect(s, noise, "out", mul, "b", NULL) <= KLY_GRAPH_CONNECTED_CONVERTED);
    KLY_EXPECT(kly_graph_connect(s, mul, "out", out, "value", NULL) <= KLY_GRAPH_CONNECTED_CONVERTED);
    KlyGraphId swz = kly_graph_add_node(s, "math.swizzle", kly_v2(440, 260));
    KLY_EXPECT(kly_graph_connect(s, noise, "out", swz, "in", NULL) <= KLY_GRAPH_CONNECTED_CONVERTED);
    SgEnv env = { kly_graph_registry_types(kly_editor_graphs(t.ed)), kly_editor_graphs(t.ed), kly_graph_get_type(g) };
    KLY_REQUIRE(sg_sets(&env, s, swz, "mask", "qq")); /* not a swizzle mask: an error badge */
    /* an instance in the root, feeding the roughness */
    KlyGraphId inst = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(200, 300));
    kly_graph_set_props(g, inst, &(KlyGraphSubgraphRef){ sid });
    KlyGraphId master = node_of(g, "output.pbr");
    KLY_EXPECT(kly_graph_connect(g, inst, "y", master, "roughness", NULL) <= KLY_GRAPH_CONNECTED_CONVERTED);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_graph_shown(t.ed) == g);
    /* double-click the instance: the subgraph on its own */
    char an[64];
    snprintf(an, sizeof an, "graph.node.%u", inst);
    KLY_REQUIRE(edt_click(&t, an, true));
    edt_frames(&t, 8); /* the clicks trickle in over frames */
    KLY_EXPECT(kly_editor_graph_shown(t.ed) == s);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "graph.crumb.root", NULL));
    /* opened through the instance: its node previews use that instance's inputs */
    const KlyGraphId *ipath = NULL;
    KLY_EXPECT_EQ_INT(kly_editor_graph_instance_path(t.ed, &ipath), 1);
    KLY_EXPECT(ipath && ipath[0] == inst);
    snprintf(an, sizeof an, "graph.node.%u", noise);
    KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    snprintf(an, sizeof an, "graph.node.%u", inst);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, an, NULL)); /* the root's nodes are not drawn */
    /* previews and badges on the subgraph's nodes */
    snprintf(an, sizeof an, "graph.preview.%u", noise);
    KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    snprintf(an, sizeof an, "graph.badge.%u", swz);
    KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    edt_frames(&t, 2);
    edt_shot(&t, "graph_subgraph_open");
    /* edits there use the subgraph's undo stack: delete the swizzle, undo */
    uint32_t root_undo = kly_graph_can_undo(g) ? 1 : 0;
    const char *root_label = kly_graph_undo_label(g);
    char root_label_copy[64];
    snprintf(root_label_copy, sizeof root_label_copy, "%s", root_label ? root_label : "");
    snprintf(an, sizeof an, "graph.node.%u", swz);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 4);
    edt_key(&t, KLY_KEY_DELETE, 0);
    edt_frames(&t, 4);
    KlyGraphNode n;
    KLY_EXPECT(!kly_graph_node(s, swz, &n));
    KLY_EXPECT_STR(kly_graph_undo_label(s), "Delete");
    edt_key(&t, KLY_KEY_Z, KLY_MOD_CTRL);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_graph_node(s, swz, &n));
    KLY_EXPECT_EQ_INT(kly_graph_can_undo(g) ? 1u : 0u, root_undo);
    KLY_EXPECT_STR(kly_graph_undo_label(g) ? kly_graph_undo_label(g) : "", root_label_copy);
    /* the breadcrumb goes back */
    KLY_REQUIRE(edt_click(&t, "graph.crumb.root", false));
    edt_frames(&t, 6);
    KLY_EXPECT(kly_editor_graph_shown(t.ed) == g);
    snprintf(an, sizeof an, "graph.node.%u", inst);
    KLY_EXPECT(kly_editor_ui_find(t.ed, an, NULL));
    /* and the instance's context menu opens it again */
    right_click(&t, an);
    edt_frames(&t, 6);
    KLY_REQUIRE(edt_click(&t, "graph.menu.open", false));
    edt_frames(&t, 6);
    KLY_EXPECT(kly_editor_graph_shown(t.ed) == s);
    KLY_EXPECT_EQ_INT(kly_editor_graph_instance_path(t.ed, NULL), 1);
    edt_shot(&t, "graph_subgraph_menu");
    KLY_EXPECT(kly_editor_graph_open_subgraph(t.ed, 0));
    KLY_EXPECT_EQ_INT(kly_editor_graph_instance_path(t.ed, NULL), 0);
    KLY_EXPECT(kly_editor_graph_open_subgraph(t.ed, kly_graph_subgraph_id(s))); /* by id: no instance */
    KLY_EXPECT_EQ_INT(kly_editor_graph_instance_path(t.ed, NULL), 0);
    KLY_EXPECT(kly_editor_graph_open_subgraph(t.ed, 0));
    KLY_EXPECT(kly_editor_graph_open_instance(t.ed, inst));
    KLY_EXPECT_EQ_INT(kly_editor_graph_instance_path(t.ed, NULL), 1);
    KLY_EXPECT(kly_editor_graph_open_subgraph(t.ed, 0));
    KLY_EXPECT(!kly_editor_graph_open_subgraph(t.ed, 9999));
    edt_fini(&t);
}
