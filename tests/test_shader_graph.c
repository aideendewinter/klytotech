/* Shader graphs on the CPU: the type and node library, connection rules
 * and conversions, validation, deterministic code generation (golden
 * files in tests/fixtures/shadergraph; KLY_UPDATE_GOLDEN=1 rewrites them),
 * constant folding and dead-node elimination, parameter layouts and .kmat
 * files, previews, slangc compiles with the cache and error mapping onto
 * nodes (skipped without slangc), and the asset importers. */
#include "kly_test.h"
#include "shader_graph_fixtures.h"

#include "kly/assets.h"
#include "kly/fs.h"
#include "kly/kdl.h"
#include "kly/material.h"
#include "kly/render.h"

#include <stdio.h>
#include <stdlib.h>

static const char *repo_root(void) {
    static char root[1024];
    if (root[0]) return root;
    snprintf(root, sizeof root, "%s", __FILE__);
    char *slash = strrchr(root, '/');
    if (!slash) slash = strrchr(root, '\\');
    if (slash) *slash = 0; /* .../tests */
    slash = strrchr(root, '/');
    if (!slash) slash = strrchr(root, '\\');
    if (slash) *slash = 0;
    else snprintf(root, sizeof root, ".");
    return root;
}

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

static uint32_t errors_on(const KlyGraphDiagList *d, KlyGraphId sub, KlyGraphId node) {
    return kly_graph_diag_count(d, sub, node, KLY_GRAPH_ERROR);
}

static void dump_diags(const KlyGraphDiagList *d) {
    kly_vec_foreach(const KlyGraphDiag, x, d) fprintf(stderr, "    diag (%u, %u) %s: %s\n", x->subgraph, x->node,
                                                    x->severity == KLY_GRAPH_ERROR ? "error" : "warning", x->msg);
}

/* Compares generated source with tests/fixtures/shadergraph/<name>.slang. */
static bool golden(const char *name, const char *source) {
    char path[1200];
    snprintf(path, sizeof path, "%s/tests/fixtures/shadergraph/%s.slang", repo_root(), name);
    const char *upd = getenv("KLY_UPDATE_GOLDEN");
    if (upd && *upd == '1') {
        return kly_fs_write(path, source, strlen(source));
    }
    size_t n = 0;
    char *want = kly_fs_read(path, &n);
    bool same = want && n == strlen(source) && memcmp(want, source, n) == 0;
    if (!same) {
        fprintf(stderr, "    golden %s differs (KLY_UPDATE_GOLDEN=1 rewrites it); generated:\n%s\n", path, source);
    }
    kly_free(want);
    return same;
}

/* ---- the type ---- */

KLY_TEST(shader_graph_type_and_node_library) {
    SgEnv e = sg_env();
    KLY_REQUIRE(e.type != NULL);
    KLY_EXPECT(kly_shader_graph_register(e.reg) == e.type); /* idempotent */
    uint32_t visible = 0;
    const char *cats[] = { "Input", "Constant", "Parameter", "Math", "Matrix", "Texture", "Procedural", "Utility", "Output", "Custom" };
    uint32_t per_cat[KLY_ARRAY_COUNT(cats)] = { 0 };
    for (uint32_t i = 0; i < kly_graph_type_node_count(e.type); i++) {
        KlyGraphNodeInfo info;
        KLY_REQUIRE(kly_graph_type_node_info(e.type, i, &info));
        if (info.hidden) continue;
        visible++;
        for (size_t c = 0; c < KLY_ARRAY_COUNT(cats); c++) per_cat[c] += info.category && strcmp(info.category, cats[c]) == 0;
    }
    KLY_EXPECT(visible >= 100);
    for (size_t c = 0; c < KLY_ARRAY_COUNT(cats); c++) {
        if (!per_cat[c]) fprintf(stderr, "    no nodes in %s\n", cats[c]);
        KLY_EXPECT(per_cat[c] > 0);
    }
    /* typed pin colours, distinct per type */
    const char *pins[] = { KLY_SG_FLOAT, KLY_SG_VEC2, KLY_SG_VEC3, KLY_SG_VEC4, KLY_SG_COLOR, KLY_SG_BOOL, KLY_SG_MAT3,
                           KLY_SG_MAT4, KLY_SG_TEXTURE, KLY_SG_SAMPLER, KLY_SG_VECTOR };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(pins); i++)
        for (size_t k = 0; k < i; k++) KLY_EXPECT(kly_graph_type_pin_color(e.type, pins[i]) != kly_graph_type_pin_color(e.type, pins[k]));
    /* props are reflected: defaults from the table */
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.pbr", 0, 0);
    KlyGraphNode n;
    KLY_REQUIRE(kly_graph_node(g, out, &n) && n.props);
    const KlyTypeDesc *td = kly_types_get(e.types, n.props_type);
    KLY_EXPECT_STR(td->name, "KlySg_output_pbr");
    bool found = false;
    for (uint32_t i = 0; i < td->field_count; i++)
        if (strcmp(td->fields[i].name, "roughness") == 0) {
            KLY_EXPECT_NEAR(*(const float *)((const uint8_t *)n.props + td->fields[i].offset), 0.5, 0);
            found = true;
        }
    KLY_EXPECT(found);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* Masked graphs may dither their alpha test under temporal AA like the
 * built-in hair cards (the outputs' "alpha_dither": the material's
 * KLY_RENDER_MATERIAL_ALPHA_DITHER, read by the shared alpha test);
 * opaque and transparent graphs never do, and the source is the same. */
KLY_TEST(shader_graph_masked_alpha_dithers_on_request) {
    SgEnv e = sg_env();
    uint32_t flags[4];
    uint64_t src[4];
    for (int k = 0; k < 4; ++k) {
        KlyGraph *g = kly_graph_create(e.type);
        KlyGraphId out = sg_add(g, "output.pbr", 400, 0);
        KLY_REQUIRE(sg_setf(&e, g, out, "blend", k == 2 ? 0.0f : k == 3 ? 2.0f : 1.0f));
        KLY_REQUIRE(sg_setf(&e, g, out, "alpha", 0.4f));
        if (k >= 1) KLY_REQUIRE(sg_setf(&e, g, out, "alpha_dither", 1));
        KlyShaderGraphOutput o;
        KLY_REQUIRE(kly_shader_graph_generate(g, &o));
        flags[k] = o.data.flags;
        src[k] = kly_hash_cstr(o.source);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(g);
    }
    KLY_EXPECT((flags[0] & KLY_RENDER_MATERIAL_ALPHA_MASK) && !(flags[0] & KLY_RENDER_MATERIAL_ALPHA_DITHER));
    KLY_EXPECT((flags[1] & KLY_RENDER_MATERIAL_ALPHA_MASK) && (flags[1] & KLY_RENDER_MATERIAL_ALPHA_DITHER));
    KLY_EXPECT(!(flags[2] & KLY_RENDER_MATERIAL_ALPHA_DITHER) && !(flags[3] & KLY_RENDER_MATERIAL_ALPHA_DITHER));
    KLY_EXPECT(src[0] == src[1]);
    sg_env_free(&e);
}

KLY_TEST(shader_graph_connections_and_conversions) {
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId uv = sg_add(g, "input.uv", 0, 0), pos = sg_add(g, "input.position", 0, 100);
    KlyGraphId add = sg_add(g, "math.add", 200, 0), len = sg_add(g, "math.length", 200, 100);
    KlyGraphId col = sg_add(g, "const.color", 0, 200), out = sg_add(g, "output.pbr", 400, 0);
    KlyGraphId tex = sg_add(g, "param.texture", 0, 300), smp = sg_add(g, "texture.sampler", 0, 400);
    /* dynamic vectors take any width */
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, uv, "uv", add, "a", NULL), KLY_GRAPH_CONNECTED);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, pos, "position", len, "in", NULL), KLY_GRAPH_CONNECTED);
    /* colour <-> vec4: same data, no node */
    KlyGraphId v4 = sg_add(g, "matrix.multiply_vec4", 200, 200);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, col, "out", v4, "v", NULL), KLY_GRAPH_CONNECTED);
    /* fixed types convert through a hidden node */
    uint32_t before = kly_graph_node_count(g);
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, pos, "position", out, "metallic", NULL), KLY_GRAPH_CONNECTED_CONVERTED);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), before + 1);
    bool conv = false;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++) conv = conv || strcmp(kly_graph_node_at(g, i).type, "convert.vec3.float") == 0;
    KLY_EXPECT(conv);
    /* textures and samplers only connect to themselves */
    KLY_EXPECT_EQ_INT(kly_graph_can_connect(g, tex, "out", out, "roughness"), KLY_GRAPH_ERR_TYPE);
    KLY_EXPECT_EQ_INT(kly_graph_can_connect(g, smp, "sampler", add, "b"), KLY_GRAPH_ERR_TYPE);
    /* cycles are refused */
    KlyGraphId m2 = sg_add(g, "math.multiply", 300, 0);
    KLY_EXPECT(sg_link(g, add, "out", m2, "a"));
    KLY_EXPECT_EQ_INT(kly_graph_connect(g, m2, "out", add, "b", NULL), KLY_GRAPH_ERR_CYCLE);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

KLY_TEST(shader_graph_validation_diagnostics) {
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphDiagList d = { 0 };
    /* no output node */
    sg_add(g, "input.uv", 0, 0);
    KLY_EXPECT(kly_graph_validate(g, &d) > 0);
    KLY_EXPECT(errors_on(&d, 0, 0) > 0);
    /* two outputs: the second is flagged */
    sg_add(g, "output.pbr", 300, 0);
    KlyGraphId second = sg_add(g, "output.unlit", 300, 200);
    kly_vec_clear(&d);
    kly_graph_validate(g, &d);
    KLY_EXPECT(errors_on(&d, 0, second) > 0);
    kly_graph_remove(g, second);
    /* bad swizzle, bad custom declaration, nameless parameter */
    KlyGraphId sw = sg_add(g, "math.swizzle", 0, 300);
    sg_sets(&e, g, sw, "mask", "xq");
    KlyGraphId cu = sg_add(g, "custom.slang", 0, 400);
    sg_sets(&e, g, cu, "inputs", "float3 a, banana b");
    KlyGraphId pa = sg_add(g, "param.float", 0, 500);
    sg_sets(&e, g, pa, "name", "");
    kly_vec_clear(&d);
    kly_graph_validate(g, &d);
    KLY_EXPECT(errors_on(&d, 0, sw) > 0);
    KLY_EXPECT(errors_on(&d, 0, cu) > 0);
    KLY_EXPECT(errors_on(&d, 0, pa) > 0);
    KLY_EXPECT_EQ_INT(errors_on(&d, 0, 0), 0);
    /* fragment-only input feeding the vertex offset: an error on that node */
    kly_graph_remove(g, sw);
    kly_graph_remove(g, cu);
    kly_graph_remove(g, pa);
    KlyGraphId out = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++)
        if (strcmp(kly_graph_node_at(g, i).type, "output.pbr") == 0) out = kly_graph_node_at(g, i).id;
    KlyGraphId scr = sg_add(g, "input.screen", 0, 600);
    KlyGraphId comb = sg_add(g, "math.combine", 200, 600);
    KLY_EXPECT(sg_link(g, scr, "depth", comb, "y"));
    KLY_EXPECT(sg_link(g, comb, "xyz", out, "vertex_offset"));
    KlyShaderGraphOutput o;
    KLY_EXPECT(!kly_shader_graph_generate(g, &o));
    KLY_EXPECT(errors_on(&o.diags, 0, scr) > 0);
    if (!errors_on(&o.diags, 0, scr)) dump_diags(&o.diags);
    kly_shader_graph_output_free(&o);
    kly_vec_free(&d);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* ---- code generation ---- */

KLY_TEST(shader_graph_codegen_golden) {
    SgEnv e = sg_env();
    struct { const char *name; KlyGraph *(*make)(const SgEnv *); } cases[] = {
        { "pond", sg_graph_pond }, { "portal", sg_graph_portal }, { "toon", sg_graph_toon } };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(cases); i++) {
        KlyGraph *g = cases[i].make(&e);
        KlyShaderGraphOutput o;
        bool ok = kly_shader_graph_generate(g, &o);
        if (!ok) dump_diags(&o.diags);
        KLY_EXPECT(ok);
        if (ok) KLY_EXPECT(golden(cases[i].name, o.source));
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(g);
    }
    sg_env_free(&e);
}

/* The same graph content gives the same bytes whatever the editing
 * history: built twice in different orders, and after a save/load. */
KLY_TEST(shader_graph_codegen_is_deterministic) {
    SgEnv e = sg_env();
    KlyGraph *a = sg_graph_pond(&e);
    KlyShaderGraphOutput oa, ob, oc;
    KLY_REQUIRE(kly_shader_graph_generate(a, &oa));
    /* undo everything and redo it: same ids, same content */
    while (kly_graph_undo(a)) {}
    while (kly_graph_redo(a)) {}
    KLY_REQUIRE(kly_shader_graph_generate(a, &ob));
    KLY_EXPECT_STR(oa.source, ob.source);
    KlyStrBuf text = { 0 };
    kly_graph_save(a, &text);
    KlyGraph *b = kly_graph_load(e.reg, kly_sb_str(&text), NULL);
    KLY_REQUIRE(b != NULL);
    KLY_REQUIRE(kly_shader_graph_generate(b, &oc));
    KLY_EXPECT_STR(oa.source, oc.source);
    /* the framework's compile (payload bytes) agrees */
    KlyGraphCompiled ca, cb;
    KLY_EXPECT(kly_graph_compile(a, &ca));
    KLY_EXPECT(kly_graph_compile(b, &cb));
    KLY_EXPECT_EQ_U64(ca.hash, cb.hash);
    kly_graph_compiled_free(&ca);
    kly_graph_compiled_free(&cb);
    /* moving a node is not content the code depends on */
    kly_graph_move_node(b, kly_graph_node_at(b, 0).id, kly_v2(-500, -500));
    kly_shader_graph_output_free(&oc);
    KLY_REQUIRE(kly_shader_graph_generate(b, &oc));
    KLY_EXPECT_STR(oa.source, oc.source);
    kly_sb_free(&text);
    kly_shader_graph_output_free(&oa);
    kly_shader_graph_output_free(&ob);
    kly_shader_graph_output_free(&oc);
    kly_graph_destroy(a);
    kly_graph_destroy(b);
    sg_env_free(&e);
}

KLY_TEST(shader_graph_constant_folding_and_dead_nodes) {
    SgEnv e = sg_env();
    KlyGraph *g = sg_graph_toon(&e);
    KlyShaderGraphOutput o;
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    /* (2 * 0.25) + 0.25 folded into the roughness literal */
    KLY_EXPECT(strstr(o.source, "s.roughness = 0.75;") != NULL);
    KLY_EXPECT(o.folded >= 2);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    /* the portal's Voronoi node never reaches the output: no code */
    g = sg_graph_portal(&e);
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    KLY_EXPECT(strstr(o.source, "sg_voronoi") == NULL);
    KLY_EXPECT(strstr(o.source, "sg_sub1_p") != NULL || strstr(o.source, "sg_sub") != NULL);
    KLY_EXPECT(strstr(o.source, "sg_custom_") != NULL);
    KLY_EXPECT(strstr(o.source, "#line 1 \"sgnode-0-") != NULL);
    kly_shader_graph_output_free(&o);
    /* transcendental functions are left to slangc where the result isn't exact (host libm never decides) */
    KlyGraph *h = sg_graph_pbr_constant(&e, (float[4]){ 1, 0, 0, 1 }, 0, 0.5f);
    KlyGraphId out = kly_graph_node_at(h, 0).id;
    KlyGraphId c = sg_add(h, "const.float", 0, 300), s = sg_add(h, "math.sin", 100, 300);
    sg_setf(&e, h, c, "value", 0.5f);
    sg_link(h, c, "out", s, "in");
    sg_link(h, s, "out", out, "roughness");
    KLY_REQUIRE(kly_shader_graph_generate(h, &o));
    KLY_EXPECT(strstr(o.source, "sin(0.5)") != NULL);
    /* constant outputs become the fallback factors */
    KLY_EXPECT_NEAR(o.data.fallback_color.x, 1, 0);
    KLY_EXPECT_NEAR(o.data.fallback_color.y, 0, 0);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(h);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* A float output of `type` fed into the roughness of a constant PBR graph. */
static KlyShaderGraphOutput sg_roughness_of(SgEnv *e, KlyGraph *h, KlyGraphId node) {
    KlyGraphId out = kly_graph_node_at(h, 0).id;
    sg_link(h, node, "out", out, "roughness");
    KlyShaderGraphOutput o;
    memset(&o, 0, sizeof o);
    if (!kly_shader_graph_generate(h, &o)) dump_diags(&o.diags);
    (void)e;
    return o;
}

KLY_TEST(shader_graph_partial_folding_and_exact_transcendentals) {
    SgEnv e = sg_env();
    float base[4] = { 1, 1, 1, 1 };
    /* exp2(-1) = 0.5 exactly: folded; exp2(0.3) stays */
    for (int k = 0; k < 2; k++) {
        KlyGraph *h = sg_graph_pbr_constant(&e, base, 0, 0.5f);
        KlyGraphId c = sg_add(h, "const.float", 0, 300), x = sg_add(h, "math.exp2", 100, 300);
        sg_setf(&e, h, c, "value", k ? 0.3f : -1.0f);
        sg_link(h, c, "out", x, "in");
        KlyShaderGraphOutput o = sg_roughness_of(&e, h, x);
        KLY_REQUIRE(o.source != NULL);
        KLY_EXPECT((strstr(o.source, "s.roughness = 0.5;") != NULL) == (k == 0));
        KLY_EXPECT((strstr(o.source, "exp2(") != NULL) == (k == 1));
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(h);
    }
    /* pow(4, 3) = 64 and log2(8) = 3 fold; pow(3, 2) does not (GPUs compute exp2(2 log2 3)) */
    struct { const char *node; float a, b; const char *want; } pts[] = {
        { "math.pow", 4, 3, "s.roughness = 64.0;" }, { "math.log2", 8, 0, "s.roughness = 3.0;" },
        { "math.pow", 3, 2, "pow(3.0, 2.0)" }, { "math.cos", 0, 0, "s.roughness = 1.0;" },
    };
    for (uint32_t i = 0; i < KLY_ARRAY_COUNT(pts); i++) {
        KlyGraph *h = sg_graph_pbr_constant(&e, base, 0, 0.5f);
        KlyGraphId x = sg_add(h, pts[i].node, 100, 300);
        bool bin = strcmp(pts[i].node, "math.pow") == 0;
        KlyGraphId a = sg_add(h, "const.float", 0, 300);
        sg_setf(&e, h, a, "value", pts[i].a);
        sg_link(h, a, "out", x, bin ? "a" : "in");
        if (bin) {
            KlyGraphId b = sg_add(h, "const.float", 0, 400);
            sg_setf(&e, h, b, "value", pts[i].b);
            sg_link(h, b, "out", x, "b");
        }
        KlyShaderGraphOutput o = sg_roughness_of(&e, h, x);
        KLY_REQUIRE(o.source != NULL);
        if (!strstr(o.source, pts[i].want)) fprintf(stderr, "    %s: wanted %s in\n%s\n", pts[i].node, pts[i].want, o.source);
        KLY_EXPECT(strstr(o.source, pts[i].want) != NULL);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(h);
    }
    /* remap of time with constant ranges: one multiply-add, scale and offset folded */
    {
        KlyGraph *h = sg_graph_pbr_constant(&e, base, 0, 0.5f);
        KlyGraphId t = sg_add(h, "input.time", 0, 300), r = sg_add(h, "math.remap", 100, 300);
        KlyGraphId lo = sg_add(h, "const.float", 0, 400), hi = sg_add(h, "const.float", 0, 450);
        KlyGraphId olo = sg_add(h, "const.float", 0, 500), ohi = sg_add(h, "const.float", 0, 550);
        sg_setf(&e, h, lo, "value", 1);
        sg_setf(&e, h, hi, "value", 3);
        sg_setf(&e, h, olo, "value", 0.25f);
        sg_setf(&e, h, ohi, "value", 10.25f);
        sg_link(h, t, "time", r, "in");
        sg_link(h, lo, "out", r, "in_min");
        sg_link(h, hi, "out", r, "in_max");
        sg_link(h, olo, "out", r, "out_min");
        sg_link(h, ohi, "out", r, "out_max");
        KlyShaderGraphOutput o = sg_roughness_of(&e, h, r);
        KLY_REQUIRE(o.source != NULL);
        KLY_EXPECT(strstr(o.source, "- 1.0) * 5.0) + 0.25)") != NULL);
        KLY_EXPECT(strstr(o.source, "/ (3.0 - 1.0)") == NULL && strstr(o.source, "(10.25 - 0.25)") == NULL);
        KLY_EXPECT(o.simplified >= 1);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(h);
    }
    /* identities: time * 1 + 0, divided by 4 (a multiply), lerp at t = 0, a constant branch */
    {
        KlyGraph *h = sg_graph_pbr_constant(&e, base, 0, 0.5f);
        KlyGraphId t = sg_add(h, "input.time", 0, 300), m = sg_add(h, "math.multiply", 100, 300);
        KlyGraphId ad = sg_add(h, "math.add", 200, 300), dv = sg_add(h, "math.divide", 300, 300);
        KlyGraphId lp = sg_add(h, "math.lerp", 400, 300), br = sg_add(h, "util.branch", 500, 300);
        sg_link(h, t, "time", m, "a");    /* b defaults to 1 */
        sg_link(h, m, "out", ad, "a");    /* b defaults to 0 */
        sg_link(h, ad, "out", dv, "a");
        sg_set4(&e, h, dv, "b", 4, 4, 4, 4);
        sg_link(h, dv, "out", lp, "a");
        sg_link(h, t, "sin", lp, "b");
        sg_set4(&e, h, lp, "t", 0, 0, 0, 0);
        sg_setf(&e, h, br, "condition", 1);
        sg_link(h, lp, "out", br, "true");
        KlyShaderGraphOutput o = sg_roughness_of(&e, h, br);
        KLY_REQUIRE(o.source != NULL);
        KLY_EXPECT(strstr(o.source, "* 0.25)") != NULL);
        KLY_EXPECT(strstr(o.source, "* 1.0") == NULL && strstr(o.source, "+ 0.0") == NULL);
        KLY_EXPECT(strstr(o.source, "lerp(") == NULL && strstr(o.source, " ? ") == NULL);
        KLY_EXPECT(o.simplified >= 5);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(h);
    }
    sg_env_free(&e);
}

KLY_TEST(shader_graph_parameters_and_material_files) {
    SgEnv e = sg_env();
    KlyGraph *g = sg_graph_pond(&e);
    KlyShaderGraphOutput o;
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    /* sorted by name, 4-word values first */
    KLY_REQUIRE(o.data.param_count == 4);
    KLY_EXPECT_STR(o.data.params[0].name, "deep_color");
    KLY_EXPECT_EQ_INT(o.data.params[0].offset, 0);
    KLY_EXPECT_STR(o.data.params[1].name, "shallow_color");
    KLY_EXPECT_EQ_INT(o.data.params[1].offset, 4);
    KLY_EXPECT_STR(o.data.params[2].name, "wave_height");
    KLY_EXPECT_EQ_INT(o.data.params[2].offset, 8);
    KLY_EXPECT_EQ_INT(o.data.param_words, 10);
    KLY_EXPECT_STR(o.data.params[3].group, "Waves");
    KLY_EXPECT_NEAR(o.data.params[3].max, 4, 0);
    KLY_EXPECT(o.data.flags & KLY_MATERIAL_SHADER_VERTEX_OFFSET);
    KLY_EXPECT(o.data.flags & KLY_MATERIAL_SHADER_USES_TIME);
    /* payload round trip */
    KlyStrBuf pay = { 0 };
    o.data.source = o.source;
    kly_material_shader_write(&o.data, &pay);
    o.data.source = NULL;
    KlyMaterialShaderData back;
    KLY_REQUIRE(kly_material_shader_read(pay.data, pay.len, &back));
    KLY_EXPECT_EQ_INT(back.param_count, 4);
    KLY_EXPECT_STR(back.source, o.source);
    KLY_EXPECT_STR(back.params[1].name, "shallow_color");
    /* .kmat: canonical, sorted text; overrides pack over defaults */
    KlyMaterialFile m;
    kly_material_file_init(&m);
    m.shader = 1234567;
    kly_material_file_set(&m, "wave_speed", (float[]){ 2.0f }, 1);
    kly_material_file_set(&m, "deep_color", (float[]){ 0.0f, 0.1f, 0.2f, 1.0f }, 4);
    kly_material_file_set(&m, "unknown", (float[]){ 9.0f }, 1);
    KlyStrBuf text = { 0 };
    kly_material_file_write(&m, &text);
    KLY_EXPECT(strstr(kly_sb_cstr(&text), "deep_color") < strstr(kly_sb_cstr(&text), "wave_speed"));
    KlyMaterialFile m2;
    KLY_REQUIRE(kly_material_file_read(&m2, kly_sb_str(&text), NULL));
    KLY_EXPECT_EQ_U64(m2.shader, 1234567);
    KlyStrBuf text2 = { 0 };
    kly_material_file_write(&m2, &text2);
    KLY_EXPECT_STR(kly_sb_cstr(&text), kly_sb_cstr(&text2));
    uint32_t words[10];
    kly_material_params_pack(&back, &m2, NULL, NULL, words);
    float f;
    memcpy(&f, &words[1], 4);
    KLY_EXPECT_NEAR(f, 0.1, 1e-7);
    memcpy(&f, &words[9], 4); /* wave_speed */
    KLY_EXPECT_NEAR(f, 2.0, 0);
    memcpy(&f, &words[8], 4); /* wave_height default */
    KLY_EXPECT_NEAR(f, 0.03, 1e-7);
    kly_sb_free(&pay);
    kly_sb_free(&text);
    kly_sb_free(&text2);
    kly_material_file_free(&m);
    kly_material_file_free(&m2);
    kly_material_shader_free(&back);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

KLY_TEST(shader_graph_previews_evaluate_on_the_cpu) {
    SgEnv e = sg_env();
    KlyGraph *g = sg_graph_pond(&e);
    KlyGraphId noise = 0, tex = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++) {
        KlyGraphNode n = kly_graph_node_at(g, i);
        if (strcmp(n.type, "noise.gradient") == 0) noise = n.id;
    }
    KLY_REQUIRE(noise);
    KLY_EXPECT(kly_shader_graph_previewable(g, noise));
    uint8_t px[16 * 16 * 4];
    KLY_REQUIRE(kly_shader_graph_preview(g, noise, NULL, 16, 0.0f, px));
    uint32_t lo = 255, hi = 0;
    for (int i = 0; i < 16 * 16; i++) lo = KLY_MIN(lo, px[i * 4]), hi = KLY_MAX(hi, px[i * 4]);
    KLY_EXPECT(hi > lo + 40); /* noise varies */
    /* time moves it */
    uint8_t px2[16 * 16 * 4];
    KLY_REQUIRE(kly_shader_graph_preview(g, noise, NULL, 16, 3.0f, px2));
    KLY_EXPECT(memcmp(px, px2, sizeof px) != 0);
    tex = sg_add(g, "texture.sample", 0, 0);
    KlyGraphId p = sg_add(g, "param.texture", 0, 0);
    sg_link(g, p, "out", tex, "texture");
    KLY_EXPECT(!kly_shader_graph_previewable(g, tex));
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* ---- slangc ---- */

KLY_TEST(shader_graph_compiles_with_slangc_and_caches) {
    if (!have_slangc()) return;
    SgEnv e = sg_env();
    char cache[1024];
    snprintf(cache, sizeof cache, "%s/sg_cache", kly_test_tmpdir());
    KlyShaderCompileDesc cd = { .cache_dir = cache };
    KlyGraph *(*makers[])(const SgEnv *) = { sg_graph_pond, sg_graph_portal, sg_graph_toon };
    for (size_t i = 0; i < KLY_ARRAY_COUNT(makers); i++) {
        KlyGraph *g = makers[i](&e);
        KlyShaderGraphOutput o;
        bool ok = kly_shader_graph_build(g, &cd, &o);
        if (!ok) dump_diags(&o.diags);
        KLY_EXPECT(ok);
        KLY_EXPECT(o.data.spirv && o.data.spirv_size > 1000);
        if (o.data.spirv) {
            KLY_EXPECT_EQ_U64(o.data.spirv[0], 0x07230203u); /* SPIR-V magic */
            const char *names[] = { "vs_main", "fs_lit", "fs_depth", "fs_velocity" };
            for (size_t k = 0; k < KLY_ARRAY_COUNT(names); k++) {
                bool found = false;
                const char *b = (const char *)o.data.spirv;
                for (size_t at = 0; at + strlen(names[k]) < o.data.spirv_size && !found; at += 4)
                    found = memcmp(b + at, names[k], strlen(names[k]) + 1) == 0;
                KLY_EXPECT(found);
            }
        }
        /* cached: the .spv is reused without running slangc */
        char spv[1200];
        snprintf(spv, sizeof spv, "%s/%016llx.spv", cache, (unsigned long long)kly_shader_graph_cache_key(o.source ? o.source : ""));
        KLY_EXPECT(kly_fs_exists(spv));
        KlyShaderCompileDesc nope = { .cache_dir = cache, .slangc = "/nonexistent/slangc" };
        KlyShaderGraphOutput o2;
        KLY_EXPECT(kly_shader_graph_build(g, &nope, &o2));
        KLY_EXPECT(o2.data.spirv_size == o.data.spirv_size);
        kly_shader_graph_output_free(&o2);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(g);
    }
    sg_env_free(&e);
}

/* Slang errors land on the node they come from: in a custom node's code
 * (with the line of its code), and in generated code via the line table. */
KLY_TEST(shader_graph_slang_errors_map_to_nodes) {
    if (!have_slangc()) return;
    SgEnv e = sg_env();
    char cache[1024];
    snprintf(cache, sizeof cache, "%s/sg_cache_err", kly_test_tmpdir());
    KlyShaderCompileDesc cd = { .cache_dir = cache };
    KlyGraph *g = sg_graph_portal(&e);
    KlyGraphId cust = 0;
    for (uint32_t i = 0; i < kly_graph_node_count(g); i++)
        if (strcmp(kly_graph_node_at(g, i).type, "custom.slang") == 0) cust = kly_graph_node_at(g, i).id;
    KLY_REQUIRE(cust);
    sg_sets(&e, g, cust, "code", "float f = frac(uv.y * 8.0 - t);\nbands = f * no_such_thing;");
    KlyShaderGraphOutput o;
    KLY_EXPECT(!kly_shader_graph_build(g, &cd, &o));
    KLY_EXPECT(errors_on(&o.diags, 0, cust) > 0);
    bool line2 = false;
    kly_vec_foreach(KlyGraphDiag, d, &o.diags) line2 = line2 || (d->node == cust && strstr(d->msg, "code line 2") && strstr(d->msg, "no_such_thing"));
    KLY_EXPECT(line2);
    if (!line2) dump_diags(&o.diags);
    kly_shader_graph_output_free(&o);
    /* a compile that ran without the graph (a runtime's background compile
     * of the cooked module): the graph's text and slangc's log put the
     * same errors on the same node */
    {
        KlyShaderGraphOutput gen;
        KLY_REQUIRE(kly_shader_graph_generate(g, &gen));
        KlyShaderCompileJob *j = kly_shader_graph_compile_start(gen.source, &cd);
        KlyStrBuf log = { 0 };
        KLY_EXPECT(!kly_shader_graph_compile_finish(j, NULL, NULL, &log));
        KlyStrBuf text = { 0 };
        kly_graph_save(g, &text);
        KlyGraphDiagList dl = { 0 };
        KLY_EXPECT(kly_shader_graph_diagnose((KlyStr){ text.data, text.len }, kly_sb_cstr(&log), &dl));
        KLY_EXPECT(errors_on(&dl, 0, cust) > 0);
        kly_vec_free(&dl);
        kly_sb_free(&text);
        kly_sb_free(&log);
        kly_shader_graph_output_free(&gen);
    }
    /* an output type the custom code doesn't satisfy */
    sg_sets(&e, g, cust, "code", "bands = uv;");
    KLY_EXPECT(!kly_shader_graph_build(g, &cd, &o));
    KLY_EXPECT(errors_on(&o.diags, 0, cust) > 0);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* ---- assets ---- */

KLY_TEST(shader_graph_importers_cook_graphs_and_materials) {
    kly_shader_graph_register_importers();
    SgEnv e = sg_env();
    char root[1024], path[1200];
    snprintf(root, sizeof root, "%s/sg_project", kly_test_tmpdir());
    snprintf(path, sizeof path, "%s/assets/materials", root);
    KLY_REQUIRE(kly_fs_mkdirs(path));
    char cache[1200];
    snprintf(cache, sizeof cache, "%s/.klyto/shaders", root);
    kly_shader_graph_set_cache_dir(cache);
    KlyGraph *g = sg_graph_pond(&e);
    snprintf(path, sizeof path, "%s/assets/materials/pond.kgraph", root);
    KLY_REQUIRE(kly_graph_save_file(g, path));
    KlyAssetDb *db = kly_assets_open(&(KlyAssetDbDesc){ .project_dir = root });
    KLY_REQUIRE(db != NULL);
    KlyAssetRef gref = kly_assets_find(db, "materials/pond.kgraph");
    KLY_REQUIRE(gref);
    KlyMaterialFile m;
    kly_material_file_init(&m);
    m.shader = gref;
    kly_material_file_set(&m, "wave_height", (float[]){ 0.1f }, 1);
    KlyStrBuf text = { 0 };
    kly_material_file_write(&m, &text);
    snprintf(path, sizeof path, "%s/assets/materials/pond.kmat", root);
    KLY_REQUIRE(kly_fs_write(path, text.data, text.len));
    kly_assets_scan(db);
    kly_assets_cook(db);
    kly_assets_wait(db);
    KlyAssetInfo info;
    KLY_REQUIRE(kly_assets_info(db, gref, &info));
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);
    KLY_EXPECT_STR(kly_asset_type_name(info.type), "graph");
    KlyMappedFile f;
    KLY_REQUIRE(kly_assets_map(db, gref, &f));
    const void *pay;
    size_t n;
    KLY_REQUIRE(kly_cooked_data_view(f.data, f.size, KLY_COOKED_SHADER_KIND, &pay, &n));
    KlyMaterialShaderData sd;
    KLY_REQUIRE(kly_material_shader_read(pay, n, &sd));
    KLY_EXPECT_EQ_INT(sd.param_count, 4);
    KLY_EXPECT(have_slangc() ? sd.spirv != NULL : sd.spirv == NULL);
    kly_material_shader_free(&sd);
    kly_cooked_unmap(&f);
    KlyAssetRef mref = kly_assets_find(db, "materials/pond.kmat");
    KLY_REQUIRE(kly_assets_info(db, mref, &info));
    KLY_EXPECT_EQ_INT(info.cook_state, KLY_COOK_READY);
    KLY_EXPECT_EQ_INT((int)info.type, kly_shader_graph_material_type());
    kly_assets_close(db);
    kly_shader_graph_set_cache_dir(NULL);
    kly_material_file_free(&m);
    kly_sb_free(&text);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* The shipped shader cache: compiles also land in a directory committed
 * with the project; a copy without .klyto (a fresh cache) gets its SPIR-V
 * from there without running slangc, and a different contract or module
 * misses (the key covers both). */
KLY_TEST(shader_graph_shipped_cache_needs_no_slangc) {
    if (!have_slangc()) return;
    SgEnv e = sg_env();
    KlyGraph *g = sg_graph_toon(&e);
    char dev[1024], fresh[1024], ship[1024];
    snprintf(dev, sizeof dev, "%s/sg_ship/dev/.klyto/shaders", kly_test_tmpdir());
    snprintf(fresh, sizeof fresh, "%s/sg_ship/fresh/.klyto/shaders", kly_test_tmpdir());
    snprintf(ship, sizeof ship, "%s/sg_ship/shaders/compiled", kly_test_tmpdir());
    kly_shader_graph_set_shipped_dir(ship);
    KLY_EXPECT_STR(kly_shader_graph_shipped_dir(), ship);
    KlyShaderGraphOutput o;
    KLY_REQUIRE(kly_shader_graph_build(g, &(KlyShaderCompileDesc){ .cache_dir = dev }, &o));
    char spv[1200];
    snprintf(spv, sizeof spv, "%s/%016llx.spv", ship, (unsigned long long)kly_shader_graph_cache_key(o.source));
    KLY_EXPECT(kly_fs_exists(spv)); /* written into the shipped cache too */
    size_t n1 = o.data.spirv_size;
    kly_shader_graph_output_free(&o);
    /* a fresh copy, and no slangc at all: still compiled, from the shipped cache */
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    KLY_EXPECT(kly_shader_graph_cached(o.source, &(KlyShaderCompileDesc){ .cache_dir = fresh }));
    KLY_REQUIRE(kly_shader_graph_compile_spirv(&o, &(KlyShaderCompileDesc){ .slangc = "/nonexistent/slangc", .cache_dir = fresh }, NULL));
    KLY_EXPECT_EQ_INT(o.data.spirv_size, n1);
    kly_shader_graph_output_free(&o);
    /* another module misses (and without slangc fails) */
    KlyGraph *h = sg_graph_pbr_constant(&e, (float[4]){ 0.2f, 0.4f, 0.6f, 1 }, 0, 0.5f);
    KLY_REQUIRE(kly_shader_graph_generate(h, &o));
    KLY_EXPECT(!kly_shader_graph_cached(o.source, &(KlyShaderCompileDesc){ .cache_dir = fresh }));
    KLY_EXPECT(!kly_shader_graph_compile_spirv(&o, &(KlyShaderCompileDesc){ .slangc = "/nonexistent/slangc", .cache_dir = fresh }, NULL));
    kly_shader_graph_output_free(&o);
    kly_shader_graph_set_shipped_dir(NULL);
    KLY_EXPECT(kly_shader_graph_shipped_dir() == NULL);
    kly_graph_destroy(h);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* GPU previews of nodes inside a subgraph opened on its own: the subgraph's
 * body with its inputs at zero, as an unlit module that compiles; its
 * output ports aren't previewable (they have no outputs). */
KLY_TEST(shader_graph_previews_nodes_inside_a_subgraph) {
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.pbr", 600, 0);
    KlyGraphId sid = kly_graph_add_subgraph(g, "Edges");
    KlyGraph *s = kly_graph_subgraph(g, sid);
    char xn[] = "x", yn[] = "y", v2[] = KLY_SG_VEC2;
    KlyGraphId in = kly_graph_add_node(s, KLY_GRAPH_NODE_INPUT, kly_v2(0, 0));
    kly_graph_set_props(s, in, &(KlyGraphPort){ xn, v2 });
    KlyGraphId uv = sg_add(s, "input.uv", 0, 100);
    KlyGraphId add = sg_add(s, "math.add", 100, 0);
    KlyGraphId dx = sg_add(s, "math.ddx", 200, 0);
    KlyGraphId po = kly_graph_add_node(s, KLY_GRAPH_NODE_OUTPUT, kly_v2(300, 0));
    kly_graph_set_props(s, po, &(KlyGraphPort){ yn, v2 });
    KLY_REQUIRE(sg_link(s, in, "value", add, "a"));
    KLY_REQUIRE(sg_link(s, uv, "uv", add, "b"));
    KLY_REQUIRE(sg_link(s, add, "out", dx, "in"));
    KLY_REQUIRE(sg_link(s, dx, "out", po, "value"));
    KlyGraphId inst = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(400, 0));
    kly_graph_set_props(g, inst, &(KlyGraphSubgraphRef){ sid });
    KLY_REQUIRE(sg_link(g, inst, "y", out, "occlusion"));
    KlyShaderGraphOutput pv;
    bool ok = kly_shader_graph_preview_generate(s, dx, NULL, &pv);
    if (!ok) dump_diags(&pv.diags);
    KLY_EXPECT(ok);
    KLY_EXPECT(pv.source && strstr(pv.source, "ddx") && pv.data.model == KLY_MATERIAL_MODEL_UNLIT);
    char *src = pv.source ? kly_strdup(pv.source) : NULL;
    kly_shader_graph_output_free(&pv);
    KLY_EXPECT(kly_shader_graph_preview_generate(s, add, NULL, &pv)); /* upstream of it, too */
    kly_shader_graph_output_free(&pv);
    KLY_EXPECT(!kly_shader_graph_preview_generate(s, po, NULL, &pv)); /* an output port */
    kly_shader_graph_output_free(&pv);
    if (src && have_slangc()) {
        char cache[1024];
        snprintf(cache, sizeof cache, "%s/sg_sub_cache", kly_test_tmpdir());
        KlyShaderCompileJob *j = kly_shader_graph_compile_start(src, &(KlyShaderCompileDesc){ .cache_dir = cache });
        uint32_t *spirv = NULL;
        size_t size = 0;
        KlyStrBuf log = { 0 };
        bool built = kly_shader_graph_compile_finish(j, &spirv, &size, &log);
        if (!built) fprintf(stderr, "%s\n", kly_sb_cstr(&log));
        KLY_EXPECT(built && spirv && size > 100);
        kly_free(spirv);
        kly_sb_free(&log);
    }
    kly_free(src);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

/* Node previews of a subgraph opened through an instance use what that
 * instance passes: a constant folds into the subgraph's body, a parameter
 * is read in the instance's graph (sg_pv_in0), and opened by id the
 * subgraph previews through its first instance. A nested subgraph opened
 * through both instances sees the outer instance's value through the
 * inner one. */
KLY_TEST(shader_graph_previews_a_subgraph_with_its_instance_inputs) {
    SgEnv e = sg_env();
    KlyGraph *g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.unlit", 800, 0);
    KlyGraphId sid = kly_graph_add_subgraph(g, "Shift");
    KlyGraph *s = kly_graph_subgraph(g, sid);
    char xn[] = "x", yn[] = "y", v2[] = KLY_SG_VEC2;
    KlyGraphId in = kly_graph_add_node(s, KLY_GRAPH_NODE_INPUT, kly_v2(0, 0));
    kly_graph_set_props(s, in, &(KlyGraphPort){ xn, v2 });
    KlyGraphId uv = sg_add(s, "input.uv", 0, 100);
    KlyGraphId add = sg_add(s, "math.add", 100, 0);
    KlyGraphId po = kly_graph_add_node(s, KLY_GRAPH_NODE_OUTPUT, kly_v2(300, 0));
    kly_graph_set_props(s, po, &(KlyGraphPort){ yn, v2 });
    KLY_REQUIRE(sg_link(s, in, "value", add, "a"));
    KLY_REQUIRE(sg_link(s, uv, "uv", add, "b"));
    KLY_REQUIRE(sg_link(s, add, "out", po, "value"));
    /* instance A: a constant; instance B: a parameter */
    KlyGraphId k = sg_add(g, "const.vec2", 0, 0);
    KLY_REQUIRE(sg_set(&e, g, k, "value", (float[]){ 0.375f, 0.625f }, 2, NULL));
    KlyGraphId ia = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(400, 0));
    kly_graph_set_props(g, ia, &(KlyGraphSubgraphRef){ sid });
    KLY_REQUIRE(sg_link(g, k, "out", ia, "x"));
    KlyGraphId par = sg_add(g, "param.vector", 0, 200);
    KLY_REQUIRE(sg_sets(&e, g, par, "name", "shift"));
    KlyGraphId ib = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(400, 200));
    kly_graph_set_props(g, ib, &(KlyGraphSubgraphRef){ sid });
    KLY_REQUIRE(sg_link(g, par, "out", ib, "x"));
    KlyGraphId cmb = sg_add(g, "math.add", 600, 0);
    KLY_REQUIRE(sg_link(g, ia, "y", cmb, "a"));
    KLY_REQUIRE(sg_link(g, ib, "y", cmb, "b"));
    KLY_REQUIRE(sg_link(g, cmb, "out", out, "color"));
    KlyShaderGraphOutput pa, pb, pr;
    KLY_REQUIRE(kly_shader_graph_preview_generate_in(s, &ia, 1, add, NULL, &pa));
    KLY_REQUIRE(kly_shader_graph_preview_generate_in(s, &ib, 1, add, NULL, &pb));
    KLY_REQUIRE(kly_shader_graph_preview_generate(s, add, NULL, &pr)); /* by id: the first instance (A) */
    KLY_EXPECT(strstr(pa.source, "0.375") && strstr(pa.source, "0.625"));
    KLY_EXPECT(!strstr(pa.source, "pvi.x"));
    KLY_EXPECT(strstr(pb.source, "sg_pv_in0") && strstr(pb.source, "pvi.x") && !strstr(pb.source, "0.375"));
    KLY_EXPECT(strcmp(pr.source, pa.source) == 0);
    /* a path that doesn't lead to the subgraph: the first instance too */
    KlyShaderGraphOutput px;
    KLY_REQUIRE(kly_shader_graph_preview_generate_in(s, &cmb, 1, add, NULL, &px));
    KLY_EXPECT(strcmp(px.source, pa.source) == 0);
    kly_shader_graph_output_free(&px);
    if (have_slangc()) {
        char cache[1024];
        snprintf(cache, sizeof cache, "%s/sg_inst_cache", kly_test_tmpdir());
        KlyShaderCompileJob *j = kly_shader_graph_compile_start(pb.source, &(KlyShaderCompileDesc){ .cache_dir = cache });
        uint32_t *spirv = NULL;
        size_t size = 0;
        KlyStrBuf log = { 0 };
        bool built = kly_shader_graph_compile_finish(j, &spirv, &size, &log);
        if (!built) fprintf(stderr, "%s\n%s\n", pb.source, kly_sb_cstr(&log));
        KLY_EXPECT(built && spirv);
        kly_free(spirv);
        kly_sb_free(&log);
    }
    kly_shader_graph_output_free(&pa);
    kly_shader_graph_output_free(&pb);
    kly_shader_graph_output_free(&pr);
    /* nested: an outer subgraph instancing the inner one, its own input passed through */
    KlyGraphId oid = kly_graph_add_subgraph(g, "Outer");
    KlyGraph *os = kly_graph_subgraph(g, oid);
    KlyGraphId oin = kly_graph_add_node(os, KLY_GRAPH_NODE_INPUT, kly_v2(0, 0));
    kly_graph_set_props(os, oin, &(KlyGraphPort){ xn, v2 });
    KlyGraphId inner = kly_graph_add_node(os, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(200, 0));
    kly_graph_set_props(os, inner, &(KlyGraphSubgraphRef){ sid });
    KLY_REQUIRE(sg_link(os, oin, "value", inner, "x"));
    KlyGraphId oout = kly_graph_add_node(os, KLY_GRAPH_NODE_OUTPUT, kly_v2(400, 0));
    kly_graph_set_props(os, oout, &(KlyGraphPort){ yn, v2 });
    KLY_REQUIRE(sg_link(os, inner, "y", oout, "value"));
    KlyGraphId k2 = sg_add(g, "const.vec2", 0, 400);
    KLY_REQUIRE(sg_set(&e, g, k2, "value", (float[]){ 0.8125f, 0.1875f }, 2, NULL));
    KlyGraphId io = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(400, 400));
    kly_graph_set_props(g, io, &(KlyGraphSubgraphRef){ oid });
    KLY_REQUIRE(sg_link(g, k2, "out", io, "x"));
    KlyGraphId path[2] = { io, inner };
    KlyShaderGraphOutput pn;
    KLY_REQUIRE(kly_shader_graph_preview_generate_in(s, path, 2, add, NULL, &pn));
    KLY_EXPECT(strstr(pn.source, "0.8125") && strstr(pn.source, "0.1875"));
    kly_shader_graph_output_free(&pn);
    kly_graph_destroy(g);
    sg_env_free(&e);
}

static KlyShaderOffsetPoint offset_point(float x, float y, float z) {
    return (KlyShaderOffsetPoint){ .pos_os = kly_v3(1, 2, 3), .pos_ws = kly_v3(x, y, z), .normal_os = kly_v3(0, 1, 0),
                                   .normal_ws = kly_v3(0, 1, 0), .color = kly_v4(1, 1, 1, 1) };
}

/* The vertex offset's static part runs on the CPU: split from its animated
 * part at Add nodes, parameters read from the material's block,
 * subgraphs inlined; GPU-only nodes leave no program and warn. */
KLY_TEST(shader_graph_static_offsets_run_on_the_cpu) {
    SgEnv e = sg_env();
    KlyShaderOffsetPoint pts[64];
    for (int i = 0; i < 64; ++i) pts[i] = offset_point((float)i * 1.37f - 20.0f, 3.0f + (float)(i % 5), (float)i * 0.71f);
    KlyVec3 a[64], b[64], c[64];
    /* static and animated: the program has the static part only */
    KlyGraph *g = sg_graph_bump(&e, true, false);
    KlyShaderGraphOutput o;
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    uint32_t fl = o.data.flags;
    KLY_EXPECT((fl & KLY_MATERIAL_SHADER_STATIC_OFFSET) && (fl & KLY_MATERIAL_SHADER_ANIMATED_OFFSET));
    KLY_EXPECT(!(fl & KLY_MATERIAL_SHADER_GPU_OFFSET) && o.data.offset_program && o.data.offset_words > 4);
    uint32_t params[16] = { 0 };
    kly_material_params_pack(&o.data, NULL, NULL, NULL, params);
    KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, params, o.data.param_words, pts, 64, a));
    KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, params, o.data.param_words, pts, 64, b));
    KLY_EXPECT(memcmp(a, b, sizeof a) == 0); /* the same bits every time */
    float lo = 1e9f, hi = -1e9f;
    uint32_t sideways = 0;
    for (int i = 0; i < 64; ++i) {
        lo = fminf(lo, a[i].y), hi = fmaxf(hi, a[i].y);
        sideways += a[i].x != 0 || a[i].z != 0;
    }
    KLY_EXPECT(lo >= 0.5f && hi <= 1.5f && hi - lo > 0.2f); /* 0.5 + noise in [0, 1] */
    KLY_EXPECT_EQ_INT(sideways, 0);
    /* an override of the parameter scales the noise */
    KlyMaterialFile m;
    kly_material_file_init(&m);
    kly_material_file_set(&m, "amp", (float[]){ 2 }, 1);
    kly_material_params_pack(&o.data, &m, NULL, NULL, params);
    KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, params, o.data.param_words, pts, 64, c));
    uint32_t off = 0;
    for (int i = 0; i < 64; ++i) off += fabsf((c[i].y - 0.5f) - 2.0f * (a[i].y - 0.5f)) > 1e-5f;
    KLY_EXPECT_EQ_INT(off, 0);
    kly_material_file_free(&m);
    /* the program survives the cooked payload */
    KlyStrBuf pay = { 0 };
    kly_material_shader_write(&o.data, &pay);
    KlyMaterialShaderData back;
    KLY_REQUIRE(kly_material_shader_read(pay.data, pay.len, &back));
    KLY_EXPECT_EQ_INT(back.offset_words, o.data.offset_words);
    KLY_REQUIRE(kly_shader_graph_static_offset(&back, NULL, 0, pts, 64, b)); /* NULL params: the defaults */
    KLY_EXPECT(memcmp(a, b, sizeof a) == 0);
    kly_material_shader_free(&back);
    kly_sb_free(&pay);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    /* static only: the same values */
    g = sg_graph_bump(&e, false, false);
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    KLY_EXPECT((o.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET) && !(o.data.flags & KLY_MATERIAL_SHADER_ANIMATED_OFFSET));
    KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, NULL, 0, pts, 64, b));
    KLY_EXPECT(memcmp(a, b, sizeof a) == 0);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    /* a texture in the static part runs on the CPU too, from the image
     * bound to its parameter: y = 0.5 + noise * amp * mask.r; without an
     * image the parameter's default (white) */
    g = sg_graph_bump(&e, true, true);
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    KLY_EXPECT((o.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET) && !(o.data.flags & KLY_MATERIAL_SHADER_GPU_OFFSET));
    uint32_t warned = 0;
    kly_vec_foreach(KlyGraphDiag, d, &o.diags) warned += d->severity == KLY_GRAPH_WARNING;
    KLY_EXPECT_EQ_INT(warned, 0);
    uint32_t tparams[4];
    KLY_REQUIRE(kly_shader_graph_static_offset_textures(&o.data, tparams, 4) == 1);
    KLY_EXPECT_EQ_INT(tparams[0], kly_material_shader_param(&o.data, "mask")->offset);
    KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, NULL, 0, pts, 64, b));
    KLY_EXPECT(memcmp(a, b, sizeof a) == 0); /* white: the plain bump */
    {
        /* a 2x1 image, r = 0.25 left, 0.75 right; uv 0.25 / 0.75 hit the texel centres */
        float px[8] = { 0.25f, 0, 0, 1, 0.75f, 0, 0, 1 };
        KlyShaderOffsetImage im = { .param = tparams[0], .mip_count = 1, .mips = { { 2, 1, px } } };
        KlyShaderOffsetPoint q[2] = { pts[3], pts[3] };
        q[0].uv = kly_v2(0.25f, 0.5f);
        q[1].uv = kly_v2(0.75f, 0.5f);
        KlyVec3 r2[2], plain[2];
        KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, NULL, 0, q, 2, plain));
        KLY_REQUIRE(kly_shader_graph_static_offset_images(&o.data, NULL, 0, &im, 1, q, 2, r2));
        KLY_EXPECT_NEAR(r2[0].y - 0.5f, 0.25f * (plain[0].y - 0.5f), 1e-6);
        KLY_EXPECT_NEAR(r2[1].y - 0.5f, 0.75f * (plain[1].y - 0.5f), 1e-6);
        q[0].uv = kly_v2(0.5f, 0.5f); /* between them: bilinear */
        KLY_REQUIRE(kly_shader_graph_static_offset_images(&o.data, NULL, 0, &im, 1, q, 1, r2));
        KLY_EXPECT_NEAR(r2[0].y - 0.5f, 0.5f * (plain[0].y - 0.5f), 1e-6);
    }
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    /* custom Slang code in the static part: GPU only (nothing runs Slang on
     * the CPU), with a warning on the node */
    {
        g = kly_graph_create(e.type);
        KlyGraphId outn = sg_add(g, "output.unlit", 600, 0), cu = sg_add(g, "custom.slang", 200, 0);
        KLY_REQUIRE(sg_sets(&e, g, cu, "inputs", "float3 a"));
        KLY_REQUIRE(sg_sets(&e, g, cu, "outputs", "float3 out"));
        KLY_REQUIRE(sg_sets(&e, g, cu, "code", "out = a * 2.0;"));
        KlyGraphId k3 = sg_add(g, "const.vec3", 0, 0);
        sg_set3(&e, g, k3, "value", 0, 1, 0);
        KLY_REQUIRE(sg_link(g, k3, "out", cu, "a"));
        KLY_REQUIRE(sg_link(g, cu, "out", outn, "vertex_offset"));
        KLY_REQUIRE(kly_shader_graph_generate(g, &o));
        KLY_EXPECT((o.data.flags & KLY_MATERIAL_SHADER_GPU_OFFSET) && !(o.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET));
        KLY_EXPECT(o.data.offset_program == NULL);
        KLY_EXPECT(!kly_shader_graph_static_offset(&o.data, NULL, 0, pts, 1, b));
        warned = 0;
        kly_vec_foreach(KlyGraphDiag, d, &o.diags) {
            KlyGraphNode n;
            warned += d->severity == KLY_GRAPH_WARNING && kly_graph_node(g, d->node, &n) && strcmp(n.type, "custom.slang") == 0;
        }
        KLY_EXPECT_EQ_INT(warned, 1);
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(g);
    }
    /* the water's waves are all animated: nothing for physics, no warning */
    g = sg_graph_pond(&e);
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    KLY_EXPECT((o.data.flags & KLY_MATERIAL_SHADER_ANIMATED_OFFSET) && !(o.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET));
    KLY_EXPECT(!(o.data.flags & KLY_MATERIAL_SHADER_GPU_OFFSET));
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    /* Transcendental functions run on the CPU too (the module's own,
     * deterministic): y = sin(x) + time; the static part is sin(x) (close
     * to libm's), and the module's sg_vertex_offset_animated (what the GPU
     * adds once the CPU's part is in a terrain's vertices) holds the time
     * alone. */
    {
        g = kly_graph_create(e.type);
        KlyGraphId uo = sg_add(g, "output.unlit", 600, 0);
        KlyGraphId pos = sg_add(g, "input.position", 0, 0);
        KlyGraphId sw = sg_add(g, "math.swizzle", 100, 0);
        KLY_REQUIRE(sg_sets(&e, g, sw, "mask", "x"));
        KlyGraphId sn = sg_add(g, "math.sin", 200, 0);
        KlyGraphId cb = sg_add(g, "math.combine", 300, 0);
        KlyGraphId tm = sg_add(g, "input.time", 300, 200);
        KlyGraphId ad = sg_add(g, "math.add", 400, 0);
        KLY_REQUIRE(sg_link(g, pos, "position", sw, "in"));
        KLY_REQUIRE(sg_link(g, sw, "out", sn, "in"));
        KLY_REQUIRE(sg_link(g, sn, "out", cb, "y"));
        KLY_REQUIRE(sg_link(g, cb, "xyz", ad, "a"));
        KLY_REQUIRE(sg_link(g, tm, "time", ad, "b"));
        KLY_REQUIRE(sg_link(g, ad, "out", uo, "vertex_offset"));
        KLY_REQUIRE(kly_shader_graph_generate(g, &o));
        KLY_EXPECT((o.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET) && (o.data.flags & KLY_MATERIAL_SHADER_ANIMATED_OFFSET));
        KLY_EXPECT(!(o.data.flags & KLY_MATERIAL_SHADER_GPU_OFFSET));
        KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, NULL, 0, pts, 64, a));
        float worst = 0;
        for (int i = 0; i < 64; ++i) worst = fmaxf(worst, fabsf(a[i].y - sinf(pts[i].pos_ws.x)));
        fprintf(stderr, "    static sin vs libm: %g\n", (double)worst);
        KLY_EXPECT(worst < 1e-6f);
        const char *an = o.source ? strstr(o.source, "float3 sg_vertex_offset_animated(SgVertex v) {") : NULL;
        KLY_REQUIRE(an);
        const char *end = strstr(an, "\n}");
        KLY_REQUIRE(end);
        char body[1024];
        snprintf(body, sizeof body, "%.*s", (int)(end - an), an);
        KLY_EXPECT(strstr(body, "time") && !strstr(body, "sin("));
        kly_shader_graph_output_free(&o);
        kly_graph_destroy(g);
    }
    /* a subgraph in the static part is inlined: (amp * 3) + 1 - 0.25 */
    g = kly_graph_create(e.type);
    KlyGraphId out = sg_add(g, "output.unlit", 600, 0);
    KlyGraphId sid = kly_graph_add_subgraph(g, "Triple");
    KlyGraph *s = kly_graph_subgraph(g, sid);
    char xn[] = "x", yn[] = "y", fn[] = KLY_SG_FLOAT;
    KlyGraphId in = kly_graph_add_node(s, KLY_GRAPH_NODE_INPUT, kly_v2(0, 0));
    kly_graph_set_props(s, in, &(KlyGraphPort){ xn, fn });
    KlyGraphId mul = sg_add(s, "math.multiply", 100, 0);
    sg_set4(&e, s, mul, "b", 3, 3, 3, 3);
    KlyGraphId po = kly_graph_add_node(s, KLY_GRAPH_NODE_OUTPUT, kly_v2(300, 0));
    kly_graph_set_props(s, po, &(KlyGraphPort){ yn, fn });
    KLY_REQUIRE(sg_link(s, in, "value", mul, "a"));
    KLY_REQUIRE(sg_link(s, mul, "out", po, "value"));
    KlyGraphId amp = sg_add(g, "param.float", 0, 0);
    sg_sets(&e, g, amp, "name", "amp");
    sg_setf(&e, g, amp, "value", 2);
    KlyGraphId inst = kly_graph_add_node(g, KLY_GRAPH_NODE_SUBGRAPH, kly_v2(200, 0));
    kly_graph_set_props(g, inst, &(KlyGraphSubgraphRef){ sid });
    KLY_REQUIRE(sg_link(g, amp, "out", inst, "x"));
    KlyGraphId add = sg_add(g, "math.add", 300, 0);
    KLY_REQUIRE(sg_link(g, inst, "y", add, "a"));
    sg_set4(&e, g, add, "b", 1, 1, 1, 1);
    KlyGraphId sub = sg_add(g, "math.subtract", 400, 0);
    KLY_REQUIRE(sg_link(g, add, "out", sub, "a"));
    sg_set4(&e, g, sub, "b", 0.25f, 0.25f, 0.25f, 0.25f);
    KLY_REQUIRE(sg_link(g, sub, "out", out, "vertex_offset")); /* a float splats to xyz */
    KLY_REQUIRE(kly_shader_graph_generate(g, &o));
    KLY_EXPECT(o.data.flags & KLY_MATERIAL_SHADER_STATIC_OFFSET);
    KLY_REQUIRE(kly_shader_graph_static_offset(&o.data, NULL, 0, pts, 1, b));
    KLY_EXPECT_NEAR(b[0].x, 6.75, 0);
    KLY_EXPECT_NEAR(b[0].y, 6.75, 0);
    KLY_EXPECT_NEAR(b[0].z, 6.75, 0);
    kly_shader_graph_output_free(&o);
    kly_graph_destroy(g);
    sg_env_free(&e);
}
