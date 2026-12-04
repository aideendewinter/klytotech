/* The editor and the project's game modules: every runtime component is
 * registered in the editor, game modules are built and hosted in the
 * editor process (types only, systems never run), data the editor can't
 * read is kept, and the example round-trips through the editor: saved
 * unchanged, a module component edited and saved, Play's snapshot carrying
 * what the player sees. */
#include "test_editor_util.h"
#include "runtime_fixtures.h"

#include "kly/ecs.h"
#include "kly/editor_modules.h"
#include "kly/editor_play.h"
#include "kly/editor_undo.h"
#include "kly/module.h"
#include "kly/reflect.h"
#include "kly/runtime.h"
#include "kly/world.h"

#define MODULE_WAIT_MS 300000u /* a cold zig cache builds the example's module in tens of seconds */

/* Game modules build against the engine headers of this checkout. */
static const char *engine_headers(void) {
    static char inc[700];
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr root = kly_path_dirname(tests);
    snprintf(inc, sizeof inc, "%.*s%sinclude", (int)root.len, root.ptr, root.len ? "/" : "");
#if defined(_WIN32)
    _putenv_s("KLY_INCLUDE_DIR", inc);
#else
    setenv("KLY_INCLUDE_DIR", inc, 1);
#endif
    return inc;
}

/* Whether the zig module builds use runs here (not under every Windows
 * test setup: tests that build modules skip then, like test_module's). */
static bool zig_runs(void) {
    static int state; /* 0 unknown, 1 yes, 2 no */
    if (!state) {
        char zig[1024];
        kly_module_find_zig(zig, sizeof zig);
        const char *argv[] = { zig, "version", NULL };
        KlyStrBuf out = { 0 };
        int code = -1;
        state = kly_module_run_process(argv, &out, &code) && code == 0 ? 1 : 2;
        kly_sb_free(&out);
    }
    return state == 1;
}

#define REQUIRE_ZIG()                                                                  \
    do {                                                                               \
        if (!zig_runs()) {                                                             \
            fprintf(stderr, "    skip: zig doesn't run here (set ZIG)\n");             \
            return;                                                                    \
        }                                                                              \
    } while (0)

/* An editor that hosts game modules (the suite helpers turn them off). */
static void modules_editor(EdT *t, const char *name) {
    KlyEditorDesc d = { 0 };
    edt_init_desc(t, name, 960, 640, false, &d);
    d.no_game_modules = false;
    engine_headers();
    t->ed = kly_editor_create(&d);
}

static KlyEditorModuleInfo module_info(const KlyEditor *ed, const char *name) {
    KlyEditorModuleInfo mi = { 0 };
    for (uint32_t i = 0; i < kly_editor_module_count(ed); i++)
        if (kly_editor_module_info(ed, i, &mi) && strcmp(mi.name, name) == 0) return mi;
    memset(&mi, 0, sizeof mi);
    return mi;
}

static uint32_t module_index(const KlyEditor *ed, const char *name) {
    for (uint32_t i = 0; i < kly_editor_module_count(ed); i++) {
        KlyEditorModuleInfo mi;
        if (kly_editor_module_info(ed, i, &mi) && strcmp(mi.name, name) == 0) return i;
    }
    return UINT32_MAX;
}

/* The project's files that differ between two trees (both ways). */
static uint32_t diff_trees(const char *a, const char *b, bool quiet) {
    RfNameList fa = { 0 }, fb = { 0 };
    rf_list_files(a, "", &fa);
    rf_list_files(b, "", &fb);
    uint32_t differ = 0, i = 0, j = 0;
    while (i < fa.len || j < fb.len) {
        int c = i == fa.len ? 1 : j == fb.len ? -1 : strcmp(fa.data[i], fb.data[j]);
        if (c == 0) {
            size_t na, nb;
            char *x = rf_read_rel(a, fa.data[i], &na), *y = rf_read_rel(b, fb.data[j], &nb);
            if (!x || !y || na != nb || memcmp(x, y, na) != 0) {
                if (!quiet) fprintf(stderr, "    differs: %s\n", fa.data[i]);
                differ++;
            }
            kly_free(x);
            kly_free(y);
            i++, j++;
        } else {
            if (!quiet) fprintf(stderr, "    only in %s: %s\n", c < 0 ? "the original" : "the saved copy",
                                c < 0 ? fa.data[i] : fb.data[j]);
            differ++;
            if (c < 0) i++;
            else j++;
        }
    }
    rf_free_list(&fa);
    rf_free_list(&fb);
    return differ;
}

static bool differs(const char *a, const char *b, const char *rel) {
    size_t na, nb;
    char *x = rf_read_rel(a, rel, &na), *y = rf_read_rel(b, rel, &nb);
    bool d = !x || !y || na != nb || memcmp(x, y, na) != 0;
    kly_free(x);
    kly_free(y);
    return d;
}

static KlyEntity first_with(KlyEcs *ecs, KlyId id) {
    KlyEntity best = 0;
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { id, KLY_ACCESS_NONE, KLY_OPER_AND } } });
    for (KlyIter it = kly_query_iter(ecs, q); kly_query_next(&it);)
        for (uint32_t i = 0; i < it.count; i++)
            if (!best || kly_entity_guid(ecs, it.entities[i]) < kly_entity_guid(ecs, best)) best = it.entities[i];
    kly_query_free(ecs, q);
    return best;
}

static uint32_t count_with(KlyEcs *ecs, KlyId id) {
    KlyQuery *q = kly_query_new(ecs, &(KlyQueryDesc){ .terms = { { id, KLY_ACCESS_NONE, KLY_OPER_AND } } });
    uint32_t n = kly_query_count(ecs, q);
    kly_query_free(ecs, q);
    return n;
}

/* A float field of a component, through reflection. */
static float field_f32(KlyEcs *ecs, KlyEntity e, const char *comp, const char *field) {
    KlyId id = kly_component_lookup(ecs, comp);
    const KlyTypeDesc *t = id ? kly_component_type(ecs, id) : NULL;
    const uint8_t *v = t ? kly_get_id(ecs, e, id) : NULL;
    if (!v) return -1.0f;
    for (uint32_t i = 0; i < t->field_count; i++)
        if (strcmp(t->fields[i].name, field) == 0) {
            float f;
            memcpy(&f, v + t->fields[i].offset, sizeof f);
            return f;
        }
    return -1.0f;
}

/* ---- registration ---- */

/* Every component a running game holds (the example's runtime after a few
 * ticks) is one the editor can read, except the game module's own (the
 * runtime here doesn't build it). The runtime goes first: both ECSs set the
 * same process-wide component ids, so they don't live side by side. */
KLY_TEST(editor_registers_every_runtime_component) {
    char root[512];
    rf_copy_example(rf_dir("edmod-reg", root, sizeof root));
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    kly_runtime_new_game(rt);
    kly_runtime_run_ticks(rt, 10);
    KlyPathList names = { 0 };
    KlyEcs *re = kly_runtime_ecs(rt);
    KlyTypeRegistry *reg = kly_ecs_types(re);
    for (uint32_t i = 0; i < kly_types_count(reg); i++) {
        const KlyTypeDesc *t = kly_types_get(reg, (KlyTypeId)i);
        if (t && kly_component_lookup(re, t->name)) kly_vec_push(&names, kly_strdup(t->name));
    }
    kly_runtime_destroy(rt);
    KLY_EXPECT(names.len > 40);
    EdT t;
    edt_init(&t, "edmod_reg", 640, 480, false);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    uint32_t missing = 0;
    kly_vec_foreach(char *, n, &names) {
        if (kly_component_lookup(kly_editor_ecs(t.ed), *n)) continue;
        fprintf(stderr, "    registered by the runtime, not in the editor: %s\n", *n);
        missing++;
    }
    KLY_EXPECT_EQ_INT(missing, 0);
    kly_fs_list_free(&names);
    edt_fini(&t);
}

/* ---- kept data without modules ---- */

/* Without its module the example's game components are kept as written:
 * opening and saving leaves every file as it was. */
KLY_TEST(editor_saves_the_example_unchanged_without_its_module) {
    char src[512], root[512];
    rf_copy_example(rf_dir("edmod-keep-src", src, sizeof src));
    rf_copy_example(rf_dir("edmod-keep", root, sizeof root));
    EdT t;
    edt_init(&t, "edmod_keep", 640, 480, false);
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    edt_frames(&t, 2);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyId raw = kly_zone_raw_component(ecs, false);
    KLY_REQUIRE(raw != 0);
    KLY_EXPECT(count_with(ecs, raw) >= 1); /* the greeter */
    KLY_EXPECT(kly_component_lookup(ecs, "JacGreeter") == 0);
    KLY_REQUIRE(kly_editor_save(t.ed));
    KLY_EXPECT_EQ_INT(diff_trees(src, root, false), 0);
    edt_fini(&t);
}

/* ---- hosted modules ---- */

/* The example's module loads into the editor: its components are real
 * there (kept data adopted), its systems are listed and never run, and an
 * edit to the greeter changes only the greeter's zone. Play's snapshot carries
 * the module components, the same the player reads. */
KLY_TEST(editor_hosts_the_example_module_and_saves_an_edit) {
    REQUIRE_ZIG();
    char src[512], root[512];
    rf_copy_example(rf_dir("edmod-host-src", src, sizeof src));
    rf_copy_example(rf_dir("edmod-host", root, sizeof root));
    EdT t;
    modules_editor(&t, "edmod_host");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_modules_wait(t.ed, MODULE_WAIT_MS));
    KlyEditorModuleInfo mi = module_info(t.ed, "jac_game");
    if (!mi.loaded) fprintf(stderr, "    jac_game didn't load:\n%s\n", mi.output);
    KLY_REQUIRE(mi.loaded);
    KLY_EXPECT_EQ_INT(mi.components, 5);
    KLY_EXPECT_EQ_INT(mi.systems, 4);
    KlyModuleSystemInfo si;
    KLY_EXPECT(kly_editor_module_system(t.ed, module_index(t.ed, "jac_game"), 0, &si) &&
               strcmp(si.name, "jac.controller") == 0);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    /* systems are listed, never registered with the editor's ECS */
    KlyModuleHost *host = kly_editor_module_host(t.ed);
    KLY_REQUIRE(host != NULL);
    KLY_EXPECT(kly_module_host_types_only(host));
    for (int ph = 0; ph < KLY_PHASE_COUNT; ph++) {
        uint32_t mods[64];
        uint32_t n = kly_ecs_phase_modules(ecs, (KlyPhase)ph, mods, 64);
        for (uint32_t i = 0; i < n && i < 64; i++)
            KLY_EXPECT(mods[i] != kly_module_host_find(host, "jac_game"));
    }
    KlyId greeter_id = kly_component_lookup(ecs, "JacGreeter");
    KLY_REQUIRE(greeter_id != 0);
    KLY_EXPECT(count_with(ecs, greeter_id) >= 1);
    KlyId raw = kly_zone_raw_component(ecs, false);
    KLY_EXPECT(!raw || count_with(ecs, raw) == 0); /* every kept node adopted */
    KlyEntity greeter = first_with(ecs, greeter_id);
    KLY_REQUIRE(greeter != 0);
    uint64_t greeter_guid = kly_entity_guid(ecs, greeter);
    KLY_EXPECT_NEAR(field_f32(ecs, greeter, "JacGreeter", "radius"), 4.0, 1e-6);
    /* state stays put for a few frames: nothing runs the greeter system */
    edt_frames(&t, 5);
    KLY_EXPECT_NEAR(field_f32(ecs, greeter, "JacGreeter", "radius"), 4.0, 1e-6);
    /* saving with nothing edited leaves every file as it was */
    KLY_REQUIRE(kly_editor_save(t.ed));
    KLY_EXPECT_EQ_INT(diff_trees(src, root, false), 0);

    /* edit one field, save: only the greeter's zone changes */
    float radius = 4.5f;
    KLY_REQUIRE(kly_undo_set_field(kly_editor_undo_stack(t.ed), greeter, greeter_id, "radius", &radius));
    edt_frames(&t, 2);
    KLY_REQUIRE(kly_editor_save(t.ed));
    KlyWorld *w = NULL;
    KlyProject *p = kly_editor_project(t.ed);
    KlyEntity zent = kly_target(ecs, greeter, KLY_ID(InZone), 0);
    KlyZoneKey zone = kly_project_zone_resolve(p, kly_entity_guid(ecs, zent), &w);
    KLY_REQUIRE(zone && w);
    KlyStrBuf zp = { 0 };
    kly_project_zone_path(w, kly_world_zone_anchor(w, zone), "", &zp);
    const char *zrel = kly_sb_cstr(&zp) + (kly_sb_cstr(&zp)[0] == '/');
    KLY_EXPECT(differs(src, root, zrel));
    uint32_t changed = diff_trees(src, root, true);
    if (changed != 1) diff_trees(src, root, false);
    KLY_EXPECT_EQ_INT(changed, 1);
    size_t n;
    char *text = rf_read_rel(root, zrel, &n);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "JacGreeter radius=4.5") != NULL);
    kly_free(text);

    /* Play's snapshot carries the module components; the player reads the
     * same from the saved files */
    KlyStrBuf snap = { 0 };
    KLY_REQUIRE(kly_editor_play_snapshot(t.ed, &snap));
    KlyKdlDoc sd;
    kly_kdl_init(&sd);
    KLY_REQUIRE(kly_kdl_parse(&sd, kly_sb_str(&snap)));
    uint32_t snap_greeters = 0, snap_jac = 0;
    float snap_radius = -1;
    KlyVec(uint64_t) jac_guids = { 0 };
    KlyPathList jac_names = { 0 };
    kly_kdl_foreach_child(&sd.root, zn) {
        if (strcmp(zn->name, "zone") != 0) continue;
        KlyKdlDoc zd;
        kly_kdl_init(&zd);
        KLY_REQUIRE(kly_kdl_parse(&zd, kly_str(kly_kdl_as_str(kly_kdl_get_arg(zn, 1), ""))));
        kly_kdl_foreach_child(&zd.root, en) {
            if (strcmp(en->name, "entity") != 0) continue;
            kly_kdl_foreach_child(en, cn) {
                if (strncmp(cn->name, "Jac", 3) == 0) {
                    snap_jac++;
                    kly_vec_push(&jac_guids, kly_kdl_as_uint(kly_kdl_get_arg(en, 0), 0));
                    kly_vec_push(&jac_names, kly_strdup(cn->name));
                }
                if (strcmp(cn->name, "JacGreeter") != 0) continue;
                snap_greeters++;
                if (kly_kdl_as_uint(kly_kdl_get_arg(en, 0), 0) == greeter_guid)
                    snap_radius = (float)kly_kdl_as_float(kly_kdl_get_prop(cn, "radius"), -1);
            }
        }
        kly_kdl_free(&zd);
    }
    kly_kdl_free(&sd);
    kly_sb_free(&snap);
    KLY_EXPECT(snap_greeters >= 1);
    KLY_EXPECT(snap_jac >= snap_greeters);
    KLY_EXPECT_NEAR(snap_radius, 4.5, 1e-6);
    edt_fini(&t);

    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .build_modules = true, .engine_include = engine_headers() });
    KLY_REQUIRE(rt != NULL);
    kly_runtime_new_game(rt);
    KlyEcs *pe = kly_runtime_ecs(rt);
    KlyEntity pgreeter = kly_entity_by_guid(pe, greeter_guid);
    KLY_REQUIRE(pgreeter != 0);
    KLY_EXPECT_NEAR(field_f32(pe, pgreeter, "JacGreeter", "radius"), snap_radius, 0.0);
    /* every module component the snapshot holds on an entity the player has
     * loaded, the player has too */
    uint32_t compared = 0;
    for (uint32_t i = 0; i < jac_guids.len; i++) {
        KlyEntity pe_e = kly_entity_by_guid(pe, jac_guids.data[i]);
        if (!pe_e) continue;
        KlyId cid = kly_component_lookup(pe, jac_names.data[i]);
        KLY_EXPECT(cid && kly_has_id(pe, pe_e, cid));
        compared++;
    }
    KLY_EXPECT(compared >= 1);
    kly_vec_free(&jac_guids);
    kly_fs_list_free(&jac_names);
    kly_runtime_destroy(rt);
    kly_sb_free(&zp);
}

/* ---- a module that doesn't build ---- */

static void edit_file(const char *root, const char *rel, const char *find, const char *replace) {
    size_t n;
    char *text = rf_read_rel(root, rel, &n);
    KLY_REQUIRE(text != NULL);
    char *at = strstr(text, find);
    KLY_REQUIRE(at != NULL);
    KlyStrBuf out = { 0 };
    kly_sb_append(&out, (KlyStr){ text, (size_t)(at - text) });
    kly_sb_append_c(&out, replace);
    kly_sb_append_c(&out, at + strlen(find));
    rf_write_n(root, rel, out.data, out.len);
    kly_sb_free(&out);
    kly_free(text);
}

static bool wait_loaded(EdT *t, const char *name, uint32_t generation) {
    for (int i = 0; i < 6000; i++) {
        KlyEditorModuleInfo mi = module_info(t->ed, name);
        if (mi.loaded && mi.generation >= generation && !mi.building) return true;
        edt_frames(t, 1);
        kly_editor_modules_wait(t->ed, MODULE_WAIT_MS);
        kly_thread_sleep_ms(10);
    }
    return false;
}

#define JAC_SRC "src/jac_game/jac_game.c"

/* A module that fails to compile: its components are kept, nothing is
 * lost on save, the errors are diagnostics; fixing the source loads it
 * (hot reload), and a reload that changes a component's layout keeps the
 * editor's values. */
KLY_TEST(editor_keeps_components_of_a_module_that_fails_to_build) {
    REQUIRE_ZIG();
    char src[512], root[512];
    rf_copy_example(rf_dir("edmod-fail-src", src, sizeof src));
    rf_copy_example(rf_dir("edmod-fail", root, sizeof root));
    edit_file(root, JAC_SRC, "KLY_MODULE_DECLARE()", "KLY_MODULE_DECLARE()\nstatic int broken = undeclared_name;");
    EdT t;
    modules_editor(&t, "edmod_fail");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_modules_wait(t.ed, MODULE_WAIT_MS));
    KlyEditorModuleInfo mi = module_info(t.ed, "jac_game");
    KLY_EXPECT(!mi.loaded && mi.failed);
    const KlyModuleDiagnostic *diags;
    uint32_t nd = kly_editor_module_diagnostics(t.ed, module_index(t.ed, "jac_game"), &diags);
    bool found = false;
    for (uint32_t i = 0; i < nd; i++)
        if (diags[i].severity == KLY_DIAG_ERROR && strstr(diags[i].file, "jac_game.c") && diags[i].line > 0 &&
            strstr(diags[i].message, "undeclared_name"))
            found = true;
    if (!found) fprintf(stderr, "    no diagnostic for the error in:\n%s\n", mi.output);
    KLY_EXPECT(found);
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyId raw = kly_zone_raw_component(ecs, false);
    KLY_REQUIRE(raw != 0);
    KLY_EXPECT(count_with(ecs, raw) >= 1);
    KLY_REQUIRE(kly_editor_save(t.ed));
    uint32_t changed = diff_trees(src, root, true);
    if (changed != 1) diff_trees(src, root, false);
    KLY_EXPECT_EQ_INT(changed, 1); /* the broken source; every project file as it was */

    /* fixed: the watcher rebuilds it and the kept components are adopted */
    edit_file(root, JAC_SRC, "\nstatic int broken = undeclared_name;", "");
    edt_frames(&t, 1);
    KLY_REQUIRE(wait_loaded(&t, "jac_game", 1));
    KlyId greeter_id = kly_component_lookup(ecs, "JacGreeter");
    KLY_REQUIRE(greeter_id != 0);
    KlyEntity greeter = first_with(ecs, greeter_id);
    KLY_REQUIRE(greeter != 0);
    KLY_EXPECT_EQ_INT(count_with(ecs, raw), 0);
    float radius = 6.0f;
    KLY_REQUIRE(kly_undo_set_field(kly_editor_undo_stack(t.ed), greeter, greeter_id, "radius", &radius));

    /* a new field: the reload migrates the editor's greeter by field name */
    kly_thread_sleep_ms(20); /* a new modification time */
    edit_file(root, JAC_SRC, "    F(bool, near, KLY_READ_ONLY)", "    F(bool, near, KLY_READ_ONLY)                              \\\n    F(float, creak, KLY_NONE)");
    edt_frames(&t, 1);
    KLY_REQUIRE(wait_loaded(&t, "jac_game", 2));
    greeter = kly_entity_by_guid(ecs, kly_entity_guid(ecs, greeter));
    KLY_EXPECT_NEAR(field_f32(ecs, greeter, "JacGreeter", "radius"), 6.0, 0.0);
    KLY_EXPECT_NEAR(field_f32(ecs, greeter, "JacGreeter", "creak"), 0.0, 0.0);
    KLY_EXPECT(!kly_undo_can_undo(kly_editor_undo_stack(t.ed))); /* old-layout entries dropped */
    edt_fini(&t);
}
