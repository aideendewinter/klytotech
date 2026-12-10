/* Materials and game UI in the editor, headless: material instances
 * (.kmat) created from a graph and from another material, overrides set,
 * reset and undone through the Material panel's API (the file follows
 * every step), a selection of shader-graph nodes collapsed to a subgraph
 * computing the same values, and the UI Layout editor: a layout and a
 * style sheet edited, undone and redone, unknown content kept, and the
 * example's ui/hud.kui recreated through the editor API byte for byte.
 *
 * Screenshots: $KLY_EDITOR_SCREENSHOTS (see test_editor_util.h). GPU parts
 * skip without a device. */
#include "editor/ed_internal.h"
#include "kly/assets.h"
#include "kly/editor_ext.h"
#include "kly/editor_shader.h"
#include "kly/editor_ui.h"
#include "kly/editor_undo.h"
#include "kly/kdl.h"
#include "kly/kgui.h"
#include "kly/material.h"
#include "kly/shader_graph.h"
#include "test_editor_util.h"

static char *read_rel(EdT *t, const char *rel) {
    char path[900];
    snprintf(path, sizeof path, "%s/%s", kly_editor_project_root(t->ed), rel);
    return kly_fs_read(path, NULL);
}

static bool file_has(EdT *t, const char *rel, const char *needle) {
    char *s = read_rel(t, rel);
    bool r = s && strstr(s, needle) != NULL;
    kly_free(s);
    return r;
}

KLY_TEST(editor_material_instances_edit_and_undo) {
    EdT t;
    edt_init(&t, "material_instances", 1400, 860, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Materials", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_shader_graph_new(t.ed, "materials/glow.kgraph")); /* base_color parameter */
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 2);
    KlyAssetDb *db = kly_editor_assets(t.ed);
    uint64_t graph = kly_assets_find(db, "materials/glow.kgraph");
    KLY_REQUIRE(graph);

    /* New material from the graph: no overrides, the graph's defaults */
    uint64_t mat = kly_editor_material_create(t.ed, "materials/glow.kmat", graph);
    KLY_REQUIRE(mat);
    KLY_EXPECT_EQ_U64(kly_editor_material_current(t.ed), mat);
    KLY_EXPECT(!kly_editor_material_create(t.ed, "materials/glow.kmat", graph)); /* exists */
    float v[4];
    bool over = true;
    KLY_EXPECT(kly_editor_material_value(t.ed, mat, "base_color", v, NULL, &over));
    KLY_EXPECT(!over);
    KLY_EXPECT(!file_has(&t, "assets/materials/glow.kmat", "param"));

    /* an override: written at once, one undo step */
    uint32_t undo0 = kly_undo_depth(t.ed->undo);
    KLY_EXPECT(kly_editor_material_set(t.ed, mat, "base_color", (float[]){ 0.6f, 0.95f, 0.25f, 1.0f }, 4));
    KLY_EXPECT_EQ_INT(kly_undo_depth(t.ed->undo), undo0 + 1);
    KLY_EXPECT(file_has(&t, "assets/materials/glow.kmat", "param \"base_color\" 0.6 0.95 0.25"));
    KLY_EXPECT(kly_editor_material_value(t.ed, mat, "base_color", v, NULL, &over));
    KLY_EXPECT(over && v[1] > 0.9f);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!file_has(&t, "assets/materials/glow.kmat", "param"));
    KLY_EXPECT(kly_editor_material_value(t.ed, mat, "base_color", v, NULL, &over));
    KLY_EXPECT(!over);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(file_has(&t, "assets/materials/glow.kmat", "param \"base_color\" 0.6 0.95 0.25"));

    /* a variant copies the graph and the overrides */
    uint64_t variant = kly_editor_material_create(t.ed, "materials/glow_variant.kmat", mat);
    KLY_REQUIRE(variant);
    KLY_EXPECT(file_has(&t, "assets/materials/glow_variant.kmat", "param \"base_color\" 0.6 0.95 0.25"));
    /* reset: the graph's default again; undoable */
    KLY_EXPECT(kly_editor_material_reset(t.ed, variant, "base_color"));
    KLY_EXPECT(!file_has(&t, "assets/materials/glow_variant.kmat", "param"));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(file_has(&t, "assets/materials/glow_variant.kmat", "param \"base_color\""));

    /* the panel: parameter rows, reset button, preview */
    KLY_EXPECT(kly_editor_material_open(t.ed, mat));
    kly_editor_show_panel(t.ed, "Material", true);
    kly_editor_assets_wait(t.ed);
    edt_frames(&t, 8);
    if (t.rhi) {
        KLY_EXPECT(kly_editor_ui_find(t.ed, "material.param.base_color", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "material.reset.base_color", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "material.graph", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "material.new", NULL));
        /* The preview: requested by the panel, drawn by the GPU after the
         * frame's panels once its mesh is resident, shown the frame after.
         * Each edt_frames is one GPU frame, so a few of them. */
        KlyEditorRect pr = { 0 };
        KLY_REQUIRE(kly_editor_ui_find(t.ed, "material.preview", &pr));
        uint32_t lit = 0;
        for (int i = 0; i < 10 && lit < 200; i++) {
            edt_frames(&t, 1);
            KLY_REQUIRE(kly_editor_ui_find(t.ed, "material.preview", &pr));
            /* the lit sphere inside the preview: the material's green, or
             * the default material's white where shaders can't be compiled
             * at runtime (no slangc, as in sanitizer builds) */
            lit = 0;
            for (int y = (int)pr.y; y < (int)(pr.y + pr.h) && t.px; y++)
                for (int x = (int)pr.x; x < (int)(pr.x + pr.w); x++) {
                    const uint8_t *px = &t.px[((size_t)y * t.w + (size_t)x) * 4];
                    bool green = px[1] > 90 && px[1] > px[2] + 30 && px[1] > px[0];
                    bool white = px[0] > 170 && px[1] > 170 && px[2] > 170;
                    lit += green || white;
                }
        }
        KLY_EXPECT(lit >= 200);
    }
    edt_shot(&t, "material_panel");
    edt_fini(&t);
}

/* The pulse of the docs' portal glow, inline: time * rate -> sin -> remap
 * into 0.4..1, times the glow colour, into emissive. */
static const char pulse_inline[] =
    "graph type=\"shader\" version=1 next-id=20 {\n"
    "    node 1 \"output.pbr\" x=900 y=0\n"
    "    node 2 \"param.float\" x=0 y=300 {\n"
    "        props name=\"pulse_rate\" value=2.0 max=10.0\n"
    "    }\n"
    "    node 3 \"input.time\" x=0 y=200\n"
    "    node 4 \"math.multiply\" x=200 y=200\n"
    "    node 5 \"math.sin\" x=320 y=200\n"
    "    node 6 \"math.remap\" x=440 y=200 {\n"
    "        props {\n"
    "            in_min -1.0 -1.0 -1.0 -1.0\n"
    "            out_min 0.4 0.4 0.4 0.4\n"
    "        }\n"
    "    }\n"
    "    node 7 \"param.color\" x=0 y=0 {\n"
    "        props name=\"glow\" {\n"
    "            value 0.5 0.9 3.0 1.0\n"
    "        }\n"
    "    }\n"
    "    node 8 \"math.multiply\" x=650 y=100\n"
    "    link 9 from=3 out=\"time\" to=4 in=\"a\"\n"
    "    link 10 from=2 out=\"out\" to=4 in=\"b\"\n"
    "    link 11 from=4 out=\"out\" to=5 in=\"in\"\n"
    "    link 12 from=5 out=\"out\" to=6 in=\"in\"\n"
    "    link 13 from=7 out=\"out\" to=8 in=\"a\"\n"
    "    link 14 from=6 out=\"out\" to=8 in=\"b\"\n"
    "    link 15 from=8 out=\"out\" to=1 in=\"emissive\"\n"
    "}\n";

/* The CPU preview of node 8 (glow * pulse) at a few times, on the graph
 * with subgraphs inlined. */
static bool pulse_pixels(const KlyGraph *g, uint8_t out[3][8 * 8 * 4]) {
    KlyGraph *flat = kly_graph_flatten(g, NULL);
    if (!flat) return false;
    static const float times[3] = { 0.0f, 0.7f, 1.9f };
    bool ok = true;
    for (int i = 0; i < 3 && ok; i++) ok = kly_shader_graph_preview(flat, 8, "out", 8, times[i], out[i]);
    kly_graph_destroy(flat);
    return ok;
}

KLY_TEST(editor_graph_collapse_to_subgraph_keeps_the_output) {
    EdT t;
    edt_init(&t, "graph_collapse", 1400, 860, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Collapse", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    char path[900];
    snprintf(path, sizeof path, "%s/assets/materials", kly_editor_project_root(t.ed));
    kly_fs_mkdirs(path);
    snprintf(path, sizeof path, "%s/assets/materials/pulse.kgraph", kly_editor_project_root(t.ed));
    KLY_REQUIRE(kly_fs_write(path, pulse_inline, sizeof pulse_inline - 1));
    kly_editor_assets_wait(t.ed);
    KLY_REQUIRE(kly_editor_shader_graph_open(t.ed, "materials/pulse.kgraph"));
    kly_editor_show_panel(t.ed, "Graph", true);
    edt_frames(&t, 4);
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KLY_REQUIRE(g);
    KlyStrBuf orig = { 0 };
    kly_graph_save(g, &orig);
    static uint8_t before[3][8 * 8 * 4], after[3][8 * 8 * 4];
    KLY_REQUIRE(pulse_pixels(g, before));
    KlyShaderGraphOutput o0 = { 0 };
    KLY_EXPECT(kly_shader_graph_generate(g, &o0));

    /* collapse multiply, sin and remap (as the Graph panel's menu / Ctrl+G) */
    KlyGraphId sel[3] = { 4, 5, 6 };
    kly_editor_graph_select(t.ed, sel, 3);
    /* the name prompt first, filled with the first free name */
    KlyGraphId sub = 0;
    if (t.rhi) {
        kly_editor_graph_name_prompt(t.ed, 0);
        edt_frames(&t, 3);
        KLY_EXPECT(kly_editor_graph_name_prompt_open(t.ed));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "graph.subgraph.name", NULL));
        edt_shot(&t, "graph_subgraph_name");
        KLY_REQUIRE(edt_click(&t, "graph.subgraph.ok", false));
        edt_frames(&t, 3);
        KLY_EXPECT(!kly_editor_graph_name_prompt_open(t.ed));
        KLY_REQUIRE(kly_graph_subgraph_count(g) == 1);
        sub = kly_graph_subgraph_id(kly_graph_subgraph_at(g, 0));
        KLY_EXPECT_STR(kly_graph_subgraph_name(kly_graph_subgraph_at(g, 0)), "subgraph_1");
        /* renamed later: undoable on the root */
        KLY_EXPECT(kly_editor_graph_rename_subgraph(t.ed, sub, "pulse"));
        KLY_EXPECT_STR(kly_graph_subgraph_name(kly_graph_subgraph(g, sub)), "pulse");
        KLY_EXPECT(kly_graph_undo(g));
        KLY_EXPECT_STR(kly_graph_subgraph_name(kly_graph_subgraph(g, sub)), "subgraph_1");
        KLY_EXPECT(kly_graph_redo(g));
        KLY_EXPECT_STR(kly_graph_subgraph_name(kly_graph_subgraph(g, sub)), "pulse");
        KLY_EXPECT(!kly_editor_graph_rename_subgraph(t.ed, sub, "")); /* refused */
        /* the rename prompt (breadcrumb / instance menu) opens with its name */
        kly_editor_graph_name_prompt(t.ed, sub);
        edt_frames(&t, 3);
        KLY_EXPECT(kly_editor_graph_name_prompt_open(t.ed));
        KLY_REQUIRE(edt_click(&t, "graph.subgraph.cancel", false));
        edt_frames(&t, 2);
        KLY_EXPECT(!kly_editor_graph_name_prompt_open(t.ed));
    } else {
        sub = kly_editor_graph_collapse(t.ed, "pulse"); /* no GPU: no frames drawn, the API */
    }
    KLY_REQUIRE(sub);
    KLY_EXPECT_EQ_INT(kly_graph_subgraph_count(g), 1);
    KlyGraph *sg = kly_graph_subgraph(g, sub);
    KLY_REQUIRE(sg);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(sg), 3 + 2 + 1); /* the nodes, inputs t/rate, an output */
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), 8 - 3 + 1);  /* the instance in their place */
    edt_frames(&t, 4);
    edt_shot(&t, "graph_collapsed");
    KlyShaderGraphOutput o1 = { 0 };
    KLY_EXPECT(kly_shader_graph_generate(g, &o1));
    /* the same parameters, the same values out */
    KLY_EXPECT_EQ_INT(o1.data.param_count, o0.data.param_count);
    for (uint32_t i = 0; i < o0.data.param_count && i < o1.data.param_count; i++)
        KLY_EXPECT(!strcmp(o0.data.params[i].name, o1.data.params[i].name));
    KLY_REQUIRE(pulse_pixels(g, after));
    for (int i = 0; i < 3; i++) KLY_EXPECT(memcmp(before[i], after[i], sizeof before[i]) == 0);
    kly_shader_graph_output_free(&o0);
    kly_shader_graph_output_free(&o1);

    /* another instance of it, from the API (the search's "pulse (subgraph)") */
    KlyGraphId inst = kly_editor_graph_add_instance(t.ed, sub, kly_v2(300, 500));
    KLY_EXPECT(inst != 0);
    KLY_EXPECT(kly_graph_undo(g)); /* the instance */
    if (t.rhi) KLY_EXPECT(kly_graph_undo(g)); /* the rename */
    /* one undo step back to the inline graph */
    KLY_EXPECT(kly_graph_undo(g));
    KlyStrBuf back = { 0 };
    kly_graph_save(g, &back);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), 8);
    KLY_EXPECT(pulse_pixels(g, after));
    for (int i = 0; i < 3; i++) KLY_EXPECT(memcmp(before[i], after[i], sizeof before[i]) == 0);
    kly_sb_free(&orig);
    kly_sb_free(&back);
    edt_fini(&t);
}

static const char hud_example[] =
    "box id=\"hud\" position=\"absolute\" left=16 top=16 padding=8 gap=4 direction=\"column\" {\n"
    "    text id=\"health\" bind=\"player.JacVitals.health\" format=\"Health {0:.0}\"\n"
    "    text id=\"deaths\" bind=\"player.JacVitals.deaths\" format=\"Deaths {0}\"\n"
    "    text \"Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md\" id=\"credits\" font-size=11 "
    "color=\"#e8e0d0b0\"\n"
    "}\n";

/* The walkthrough's chapter 10 through the editor: New layout, then the
 * box's style, two bound texts and the credits line. */
static void recreate_hud(EdT *t) {
    KlyEditor *ed = t->ed;
    KLY_REQUIRE(kly_editor_ui_new_layout(ed, "ui/hud.kui"));
    uint32_t box = kly_editor_layout_by_id(ed, "hud");
    KLY_REQUIRE(box == 1);
    KLY_EXPECT(kly_editor_layout_set(ed, box, "position", "\"absolute\""));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "left", "16"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "top", "16"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "padding", "8"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "gap", "4"));
    KLY_EXPECT(kly_editor_layout_set(ed, box, "direction", "column"));
    uint32_t health = kly_editor_layout_add(ed, box, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(ed, health, "id", "health"));
    KLY_EXPECT(kly_editor_layout_bind(ed, health, "player.JacVitals.health", "Health {0:.0}"));
    uint32_t deaths = kly_editor_layout_add(ed, box, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(ed, deaths, "id", "deaths"));
    KLY_EXPECT(kly_editor_layout_bind(ed, deaths, "player.JacVitals.deaths", "Deaths {0}"));
    uint32_t credits = kly_editor_layout_add(ed, box, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(ed, credits, "id", "credits"));
    KLY_EXPECT(kly_editor_layout_set(ed, credits, "font-size", "11"));
    KLY_EXPECT(kly_editor_layout_set(ed, credits, "color", "#e8e0d0b0")); /* not KDL: a string */
    /* the text argument goes first whenever it is set */
    KLY_EXPECT(kly_editor_layout_set_text(ed, credits, "Furniture and props: KayKit by Kay Lousberg (CC0), see CREDITS.md"));
}

KLY_TEST(editor_ui_layout_recreates_the_example_hud) {
    EdT t;
    edt_init(&t, "ui_layout", 1400, 860, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hud", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    recreate_hud(&t);
    char *hud = read_rel(&t, "ui/hud.kui");
    KLY_REQUIRE(hud);
    KLY_EXPECT_STR(hud, hud_example); /* byte for byte */
    kly_free(hud);
    KLY_EXPECT_STR(kly_editor_ui_file_text(t.ed), hud_example);
    KLY_EXPECT_EQ_INT(kly_editor_layout_count(t.ed), 4);

    /* the preview builds it with kgui: three texts in a column, bindings
     * shown by their field */
    const char *tree = kly_editor_ui_preview_tree(t.ed);
    KLY_EXPECT(strstr(tree, "0 box #hud") != NULL);
    KLY_EXPECT(strstr(tree, "1 text #health \"Health <health>\"") != NULL);
    KLY_EXPECT(strstr(tree, "1 text #credits \"Furniture") != NULL);
    kly_editor_layout_select(t.ed, 2);
    kly_editor_show_panel(t.ed, "UI Preview", true);
    edt_frames(&t, 2);
    kly_editor_show_panel(t.ed, "UI Layout", true);
    edt_frames(&t, 6);
    if (t.rhi) {
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.tree.2", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.bind", NULL));
    }
    edt_shot(&t, "ui_layout_hud");
    kly_editor_show_panel(t.ed, "UI Layout", false); /* the preview may share its dock */
    edt_frames(&t, 4);
    if (t.rhi) KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.preview", NULL));
    edt_shot(&t, "ui_preview_hud");
    kly_editor_show_panel(t.ed, "UI Layout", true);

    /* edits: reorder, remove, undo, redo; the file follows each */
    KLY_EXPECT_EQ_INT(kly_editor_layout_move(t.ed, 3, -1), 2); /* deaths above health */
    char *s = read_rel(&t, "ui/hud.kui");
    KLY_EXPECT(s && strstr(s, "deaths") < strstr(s, "health\" bind"));
    kly_free(s);
    KLY_EXPECT(kly_editor_layout_remove(t.ed, kly_editor_layout_by_id(t.ed, "credits")));
    KLY_EXPECT(!file_has(&t, "ui/hud.kui", "credits"));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_undo(t.ed));
    hud = read_rel(&t, "ui/hud.kui");
    KLY_EXPECT_STR(hud, hud_example);
    kly_free(hud);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(file_has(&t, "ui/hud.kui", "text id=\"deaths\""));
    KLY_EXPECT(kly_editor_undo(t.ed));

    /* a style sheet: New style, rules, child-node properties, undo */
    KLY_REQUIRE(kly_editor_ui_new_style(t.ed, "ui/hud.kstyle"));
    KLY_EXPECT(kly_editor_style_set(t.ed, "#hud", "background", "\"#10141cc0\""));
    KLY_EXPECT(kly_editor_style_set(t.ed, "#hud", "radius", "6"));
    KLY_EXPECT(kly_editor_style_set(t.ed, "text", "color", "\"#e8e8e8\""));
    KLY_EXPECT(kly_editor_style_set(t.ed, "text", "font-size", "16"));
    char *sheet = read_rel(&t, "ui/hud.kstyle");
    KLY_EXPECT_STR(sheet, "style \"#hud\" {\n    background \"#10141cc0\"\n    radius 6\n}\n"
                             "style \"text\" {\n    color \"#e8e8e8\"\n    font-size 16\n}\n");
    kly_free(sheet);
    /* the preview loads the sheet with the layout */
    tree = kly_editor_ui_preview_tree(t.ed);
    KLY_EXPECT(strstr(tree, "#hud") != NULL);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!file_has(&t, "ui/hud.kstyle", "font-size"));
    KLY_EXPECT(kly_editor_style_remove_rule(t.ed, "#hud"));
    KLY_EXPECT(!file_has(&t, "ui/hud.kstyle", "#hud"));
    edt_frames(&t, 4);
    edt_shot(&t, "ui_style_sheet");
    /* unknown content survives an edit (an unknown node and property) */
    char path[900];
    snprintf(path, sizeof path, "%s/ui/hud.kui", kly_editor_project_root(t.ed));
    KlyStrBuf odd = { 0 };
    kly_sb_append_c(&odd, hud_example);
    kly_sb_append_c(&odd, "future-widget \"x\" shiny=#true\n");
    KLY_REQUIRE(kly_fs_write(path, odd.data, odd.len));
    kly_sb_free(&odd);
    KLY_REQUIRE(kly_editor_ui_open_file(t.ed, "ui/hud.kui"));
    KLY_EXPECT(kly_editor_layout_set(t.ed, 1, "gap", "6"));
    KLY_EXPECT(file_has(&t, "ui/hud.kui", "future-widget \"x\" shiny=#true"));
    KLY_EXPECT(file_has(&t, "ui/hud.kui", "gap=6"));

    edt_fini(&t);
}

/* The UI Layout panel shows a widget's runtime properties for its kind
 * (Behaviour: on-click, flags, slider range, image asset, nav...), with
 * typed editors; a flag toggled there is one undo step. */
KLY_TEST(editor_ui_layout_behaviour_properties) {
    EdT t;
    edt_init(&t, "ui_behaviour", 1400, 1600, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hud", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_ui_new_layout(t.ed, "ui/menu.kui"));
    uint32_t box = kly_editor_layout_by_id(t.ed, "menu");
    uint32_t slider = kly_editor_layout_add(t.ed, box, "slider", UINT32_MAX);
    uint32_t image = kly_editor_layout_add(t.ed, box, "image", UINT32_MAX);
    uint32_t button = kly_editor_layout_add(t.ed, box, "button", UINT32_MAX);
    KLY_REQUIRE(slider && image && button);
    kly_editor_show_panel(t.ed, "UI Layout", true);
    /* a slider: its range and value, not an image's fields */
    kly_editor_layout_select(t.ed, slider);
    edt_frames(&t, 4);
    if (t.rhi) {
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.prop.min", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.prop.step", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.prop.on-click", NULL));
        KLY_EXPECT(!kly_editor_ui_find(t.ed, "ui.prop.image", NULL));
        edt_shot(&t, "ui_layout_behaviour");
    }
    /* an image: the asset picker and its UVs */
    kly_editor_layout_select(t.ed, image);
    edt_frames(&t, 4);
    if (t.rhi) {
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.prop.image", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.prop.u1", NULL));
        KLY_EXPECT(!kly_editor_ui_find(t.ed, "ui.prop.min", NULL));
    }
    /* a button's Hidden flag from the panel: one step */
    kly_editor_layout_select(t.ed, button);
    edt_frames(&t, 4);
    if (t.rhi) {
        uint32_t depth = kly_undo_depth(kly_editor_undo_stack(t.ed));
        KLY_REQUIRE(edt_click(&t, "ui.prop.hidden", false));
        edt_frames(&t, 3);
        KLY_EXPECT(file_has(&t, "ui/menu.kui", "hidden=#true"));
        KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(t.ed)), depth + 1);
        KLY_EXPECT(kly_editor_undo(t.ed));
        KLY_EXPECT(!file_has(&t, "ui/menu.kui", "hidden"));
    }
    /* the same properties through the API, and image="path" in the preview */
    KLY_EXPECT(kly_editor_layout_set(t.ed, slider, "max", "10"));
    KLY_EXPECT(kly_editor_layout_set(t.ed, button, "on-click", "\"game.start\""));
    KLY_EXPECT(kly_editor_layout_set(t.ed, image, "image", "\"ui/logo.png\""));
    KLY_EXPECT(file_has(&t, "ui/menu.kui", "on-click=\"game.start\""));
    KLY_EXPECT(file_has(&t, "ui/menu.kui", "image=\"ui/logo.png\""));
    edt_fini(&t);
}

/* String tables: New strings makes ui/strings/<lang>.kstrings and opens it
 * in the panel as a table (keys, the reference language's text beside);
 * a key set or removed is one undo step; the preview shows loc keys
 * resolved. Fonts: Add font copies into ui/fonts/. */
KLY_TEST(editor_ui_string_tables_and_fonts) {
    EdT t;
    edt_init(&t, "ui_strings", 1400, 1000, true);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Words", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KLY_REQUIRE(kly_editor_ui_new_layout(t.ed, "ui/hud.kui"));
    uint32_t play = kly_editor_layout_add(t.ed, 1, "text", UINT32_MAX);
    KLY_EXPECT(kly_editor_layout_set(t.ed, play, "id", "play"));
    KLY_EXPECT(kly_editor_layout_set(t.ed, play, "loc", "\"menu.play\""));
    KLY_REQUIRE(kly_editor_ui_new_strings(t.ed, "en", "English"));
    KLY_EXPECT(!kly_editor_ui_new_strings(t.ed, "en", NULL)); /* exists */
    KLY_EXPECT(!kly_editor_ui_new_strings(t.ed, "../x", NULL));
    KLY_EXPECT_STR(kly_editor_ui_file(t.ed), "ui/strings/en.kstrings");
    KLY_EXPECT(kly_editor_ui_strings_set(t.ed, "menu.play", "Play"));
    KLY_EXPECT(kly_editor_ui_strings_set(t.ed, "menu.quit", "Quit"));
    KLY_EXPECT(file_has(&t, "ui/strings/en.kstrings", "menu.play\" \"Play\"") || file_has(&t, "ui/strings/en.kstrings", "menu.play \"Play\""));
    KLY_EXPECT(file_has(&t, "ui/strings/en.kstrings", "lang=\"en\""));
    KLY_EXPECT(kly_editor_ui_strings_set(t.ed, "menu.quit", NULL));
    KLY_EXPECT(!file_has(&t, "ui/strings/en.kstrings", "menu.quit"));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(file_has(&t, "ui/strings/en.kstrings", "menu.quit"));
    /* French: the panel lists English beside it, missing keys too */
    KLY_REQUIRE(kly_editor_ui_new_strings(t.ed, "fr", "Français"));
    KLY_EXPECT(kly_editor_ui_strings_set(t.ed, "menu.play", "Jouer"));
    kly_editor_show_panel(t.ed, "UI Layout", true);
    edt_frames(&t, 4);
    if (t.rhi) {
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.str.menu.play", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.str.menu.quit", NULL)); /* English only: shown to translate */
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.new_strings", NULL));
        KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.add_font", NULL));
        edt_shot(&t, "ui_string_table");
    }
    /* the preview: the open table over English */
    const char *tree = kly_editor_ui_preview_tree(t.ed);
    KLY_EXPECT(strstr(tree, "#play \"Jouer\"") != NULL);
    KLY_REQUIRE(kly_editor_ui_open_file(t.ed, "ui/hud.kui"));
    tree = kly_editor_ui_preview_tree(t.ed);
    KLY_EXPECT(strstr(tree, "#play \"Play\"") != NULL);
    /* a font */
    char src[700];
    snprintf(src, sizeof src, "%s/MyFace.ttf", t.dir);
    KLY_REQUIRE(kly_fs_write(src, "not really a font", 17));
    KLY_EXPECT(kly_editor_ui_add_font(t.ed, src));
    KLY_EXPECT(!kly_editor_ui_add_font(t.ed, "/no/such.ttf"));
    char *f = read_rel(&t, "ui/fonts/MyFace.ttf");
    KLY_EXPECT(f != NULL);
    kly_free(f);
    const char *one[1] = { src };
    KLY_EXPECT_EQ_INT(kly_editor_import_assets(t.ed, one, 1, NULL), 1); /* Import Assets routes fonts there too */
    f = read_rel(&t, "ui/fonts/MyFace_2.ttf");
    KLY_EXPECT(f != NULL);
    kly_free(f);
    edt_fini(&t);
}

/* UI Layout: a widget moved under another container (the API, and Move out
 * from the panel), refused inside itself; the custom widget in the Add
 * palette; Del with UI Layout focused removes the widget, not the entity;
 * an enum style property as a combo of its values. */
KLY_TEST(editor_ui_layout_reparent_custom_delete_enums) {
    EdT t;
    edt_init(&t, "ui_reparent", 1400, 1600, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Hud", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEntity ent = kly_editor_create_entity(t.ed, "Keeper", kly_v3(0, 1, 0));
    kly_editor_select(t.ed, ent);
    KLY_REQUIRE(kly_editor_ui_new_layout(t.ed, "ui/menu.kui"));
    uint32_t root = kly_editor_layout_by_id(t.ed, "menu");
    uint32_t a = kly_editor_layout_add(t.ed, root, "box", UINT32_MAX);
    KLY_REQUIRE(a);
    KLY_REQUIRE(kly_editor_layout_set(t.ed, a, "id", "\"panel_a\""));
    uint32_t b = kly_editor_layout_add(t.ed, root, "box", UINT32_MAX);
    KLY_REQUIRE(b);
    KLY_REQUIRE(kly_editor_layout_set(t.ed, b, "id", "\"panel_b\""));
    uint32_t label = kly_editor_layout_add(t.ed, kly_editor_layout_by_id(t.ed, "panel_a"), "text", UINT32_MAX);
    KLY_REQUIRE(label);
    KLY_REQUIRE(kly_editor_layout_set(t.ed, label, "id", "\"label\""));
    /* the label from panel_a to panel_b: one undo step */
    uint32_t depth = kly_undo_depth(kly_editor_undo_stack(t.ed));
    uint32_t moved = kly_editor_layout_reparent(t.ed, kly_editor_layout_by_id(t.ed, "label"), kly_editor_layout_by_id(t.ed, "panel_b"),
                                                UINT32_MAX);
    KLY_REQUIRE(moved);
    KLY_EXPECT_EQ_INT(kly_undo_depth(kly_editor_undo_stack(t.ed)), depth + 1);
    char *text = kly_editor_ui_file_text(t.ed) ? kly_strdup(kly_editor_ui_file_text(t.ed)) : NULL;
    KLY_REQUIRE(text);
    char *pb = strstr(text, "panel_b"), *lb = strstr(text, "\"label\"");
    KLY_EXPECT(pb && lb && lb > pb);
    kly_free(text);
    /* a container under its own child: refused */
    KLY_EXPECT_EQ_INT(kly_editor_layout_reparent(t.ed, kly_editor_layout_by_id(t.ed, "panel_b"),
                                                 kly_editor_layout_by_id(t.ed, "label"), UINT32_MAX),
                      0);
    KLY_EXPECT_EQ_INT(kly_editor_layout_reparent(t.ed, kly_editor_layout_by_id(t.ed, "menu"),
                                                 kly_editor_layout_by_id(t.ed, "panel_b"), UINT32_MAX),
                      0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    text = kly_strdup(kly_editor_ui_file_text(t.ed));
    pb = strstr(text, "panel_b"), lb = strstr(text, "\"label\"");
    KLY_EXPECT(pb && lb && lb < pb);
    kly_free(text);
    /* the panel: custom in the Add palette, Move out, Del */
    kly_editor_show_panel(t.ed, "UI Layout", true);
    kly_editor_layout_select(t.ed, kly_editor_layout_by_id(t.ed, "label"));
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_click(&t, "ui.add", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.add.custom", NULL));
    KLY_REQUIRE(edt_click(&t, "ui.add.custom", false));
    edt_frames(&t, 3);
    KLY_EXPECT(strstr(kly_editor_ui_file_text(t.ed), "custom") != NULL);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    kly_editor_layout_select(t.ed, kly_editor_layout_by_id(t.ed, "label"));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "ui.outdent", false));
    edt_frames(&t, 3);
    text = kly_strdup(kly_editor_ui_file_text(t.ed));
    pb = strstr(text, "panel_a"), lb = strstr(text, "\"label\"");
    KLY_EXPECT(pb && lb); /* now panel_a's sibling, after it */
    kly_free(text);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    /* Del with the panel focused: the widget goes, the entity stays */
    uint32_t label_node = kly_editor_layout_by_id(t.ed, "label");
    kly_editor_layout_select(t.ed, label_node);
    edt_frames(&t, 3);
    char an[32];
    snprintf(an, sizeof an, "ui.tree.%u", label_node);
    KLY_REQUIRE(edt_click(&t, an, false));
    edt_frames(&t, 2);
    edt_key(&t, KLY_KEY_DELETE, 0);
    edt_frames(&t, 3);
    KLY_EXPECT_EQ_INT(kly_editor_layout_by_id(t.ed, "label"), 0);
    KLY_EXPECT(kly_entity_alive(kly_editor_ecs(t.ed), ent));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_layout_by_id(t.ed, "label") != 0);
    /* an enum property: its values, shown as a combo */
    const char *names[16];
    KlyGuiProp dirp;
    KLY_REQUIRE(kly_gui_prop_from_name("direction", &dirp));
    uint32_t nv = kly_gui_prop_values(dirp, names, 16);
    KLY_EXPECT(nv >= 2);
    bool has_column = false;
    for (uint32_t i = 0; i < nv && i < 16; i++) has_column |= !strcmp(names[i], "column");
    KLY_EXPECT(has_column);
    KlyGuiProp widthp;
    KLY_REQUIRE(kly_gui_prop_from_name("width", &widthp));
    KLY_EXPECT_EQ_INT(kly_gui_prop_values(widthp, names, 16), 0); /* not an enum */
    KLY_REQUIRE(kly_editor_layout_set(t.ed, kly_editor_layout_by_id(t.ed, "panel_a"), "direction", "\"row\""));
    kly_editor_layout_select(t.ed, kly_editor_layout_by_id(t.ed, "panel_a"));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "ui.prop.direction", NULL));
    edt_fini(&t);
}
