/* The editor and the project's game modules: every runtime component is
 * registered in the editor, game modules are built and hosted in the
 * editor process (types only, systems never run), data the editor can't
 * read is kept, and the example round-trips through the editor: saved
 * unchanged, a module component edited and saved, Play's snapshot carrying
 * what the player sees. */
#include "test_editor_util.h"
#include "runtime_fixtures.h"

#include "kly/camera.h"
#include "kly/ecs.h"
#include "kly/editor_modules.h"
#include "kly/editor_play.h"
#include "kly/editor_undo.h"
#include "kly/module.h"
#include "kly/reflect.h"
#include "kly/runtime.h"
#include "kly/world.h"

#include <math.h>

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
    KlyEditorModuleInfo mi = module_info(t.ed, KLY_SCRIPTS_MODULE);
    if (!mi.loaded) fprintf(stderr, "    the scripts didn't load:\n%s\n", mi.output);
    KLY_REQUIRE(mi.loaded);
    KLY_EXPECT_EQ_INT(mi.components, 5);
    KLY_EXPECT_EQ_INT(mi.systems, 0); /* scripts' callbacks are dispatched by the runtime, not here */
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    /* systems are listed, never registered with the editor's ECS */
    KlyModuleHost *host = kly_editor_module_host(t.ed);
    KLY_REQUIRE(host != NULL);
    KLY_EXPECT(kly_module_host_types_only(host));
    for (int ph = 0; ph < KLY_PHASE_COUNT; ph++) {
        uint32_t mods[64];
        uint32_t n = kly_ecs_phase_modules(ecs, (KlyPhase)ph, mods, 64);
        for (uint32_t i = 0; i < n && i < 64; i++)
            KLY_EXPECT(mods[i] != kly_module_host_find(host, KLY_SCRIPTS_MODULE));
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

#define JAC_SRC "scripts/JacDoor.c"

/* A module that fails to compile: its components are kept, nothing is
 * lost on save, the errors are diagnostics; fixing the source loads it
 * (hot reload), and a reload that changes a component's layout keeps the
 * editor's values. */
KLY_TEST(editor_keeps_components_of_a_module_that_fails_to_build) {
    REQUIRE_ZIG();
    char src[512], root[512];
    rf_copy_example(rf_dir("edmod-fail-src", src, sizeof src));
    rf_copy_example(rf_dir("edmod-fail", root, sizeof root));
    edit_file(root, JAC_SRC, "#include \"kly/script.h\"\n", "#include \"kly/script.h\"\nstatic int broken = undeclared_name;\n");
    EdT t;
    modules_editor(&t, "edmod_fail");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_modules_wait(t.ed, MODULE_WAIT_MS));
    KlyEditorModuleInfo mi = module_info(t.ed, KLY_SCRIPTS_MODULE);
    KLY_EXPECT(!mi.loaded && mi.failed);
    const KlyModuleDiagnostic *diags;
    uint32_t nd = kly_editor_module_diagnostics(t.ed, module_index(t.ed, KLY_SCRIPTS_MODULE), &diags);
    bool found = false;
    for (uint32_t i = 0; i < nd; i++)
        if (diags[i].severity == KLY_DIAG_ERROR && strstr(diags[i].file, "JacDoor.c") && diags[i].line > 0 &&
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
    edit_file(root, JAC_SRC, "static int broken = undeclared_name;\n", "");
    edt_frames(&t, 1);
    KLY_REQUIRE(wait_loaded(&t, KLY_SCRIPTS_MODULE, 1));
    KlyId greeter_id = kly_component_lookup(ecs, "JacGreeter");
    KLY_REQUIRE(greeter_id != 0);
    KlyEntity greeter = first_with(ecs, greeter_id);
    KLY_REQUIRE(greeter != 0);
    KLY_EXPECT_EQ_INT(count_with(ecs, raw), 0);
    float radius = 6.0f;
    KLY_REQUIRE(kly_undo_set_field(kly_editor_undo_stack(t.ed), greeter, greeter_id, "radius", &radius));

    /* a new field: the reload migrates the editor's greeter by field name */
    kly_thread_sleep_ms(20); /* a new modification time */
    edit_file(root, "scripts/JacGreeter.c", "    F(bool, near, KLY_READ_ONLY)", "    F(bool, near, KLY_READ_ONLY)                              \\\n    F(float, creak, KLY_NONE)");
    edt_frames(&t, 1);
    KLY_REQUIRE(wait_loaded(&t, KLY_SCRIPTS_MODULE, 2));
    greeter = kly_entity_by_guid(ecs, kly_entity_guid(ecs, greeter));
    KLY_EXPECT_NEAR(field_f32(ecs, greeter, "JacGreeter", "radius"), 6.0, 0.0);
    KLY_EXPECT_NEAR(field_f32(ecs, greeter, "JacGreeter", "creak"), 0.0, 0.0);
    KLY_EXPECT(!kly_undo_can_undo(kly_editor_undo_stack(t.ed))); /* old-layout entries dropped */
    edt_fini(&t);
}

/* A build whose compiler never starts reports no error lines: it still
 * counts as an error in Problems, never as "every module built". */
KLY_TEST(editor_counts_a_build_that_could_not_run_as_an_error) {
    REQUIRE_ZIG();
    char root[512];
    rf_copy_example(rf_dir("edmod-nozig", root, sizeof root));
    const char *had = getenv("ZIG");
    char saved[1024] = "";
    if (had) snprintf(saved, sizeof saved, "%s", had);
    char bogus[600];
    snprintf(bogus, sizeof bogus, "%s/no-such-zig", root);
#if defined(_WIN32)
    _putenv_s("ZIG", bogus);
#else
    setenv("ZIG", bogus, 1);
#endif
    EdT t;
    modules_editor(&t, "edmod_nozig");
    KLY_REQUIRE_OR_GOTO(kly_editor_open_project(t.ed, root), done);
    KLY_REQUIRE_OR_GOTO(kly_editor_modules_wait(t.ed, MODULE_WAIT_MS), done);
    KlyEditorModuleInfo mi = module_info(t.ed, KLY_SCRIPTS_MODULE);
    KLY_EXPECT(!mi.loaded && mi.failed);
    uint32_t errors = 0;
    KLY_EXPECT(kly_editor_problem_count(t.ed, &errors) >= 1);
    KLY_EXPECT(errors >= 1);
    const KlyModuleDiagnostic *diags;
    uint32_t nd = kly_editor_module_diagnostics(t.ed, module_index(t.ed, KLY_SCRIPTS_MODULE), &diags);
    bool said = false;
    for (uint32_t i = 0; i < nd; i++) said |= diags[i].severity == KLY_DIAG_ERROR && strstr(diags[i].message, "the build failed") != NULL;
    KLY_EXPECT(said);
done:
    edt_fini(&t);
#if defined(_WIN32)
    _putenv_s("ZIG", saved); /* empty removes it */
#else
    if (saved[0]) setenv("ZIG", saved, 1);
    else unsetenv("ZIG");
#endif
}

/* ---- component scripts: New Script ---- */

/* Add Component > New Script... on an entity: scripts/<Name>.c from the
 * template, built and hosted (the scripts module, unlisted), added to the
 * entity as an edit; an edit to the source reloads it with the value kept;
 * saved, Play's snapshot carries it and a runtime built from the files runs
 * it (on_update moves the entity). */
/* File > New Script... (and the Assets panel's New Script): a script that
 * isn't attached to anything, or a header for the scripts to share. */
KLY_TEST(editor_new_script_dialog_makes_scripts_and_headers) {
    EdT t;
    modules_editor(&t, "edmod_new_source");
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Sources", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    uint32_t entities = kly_entity_count(kly_editor_ecs(t.ed));
    KLY_REQUIRE(kly_editor_run_command(t.ed, "file.new_script"));
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "new_source.name", NULL));
    edt_key(&t, KLY_KEY_A, KLY_MOD_CTRL);
    kly_editor_ui_type(t.ed, "Lever");
    edt_frames(&t, 2);
    edt_key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    char file[700];
    snprintf(file, sizeof file, "%s/Sources/scripts/Lever.c", t.dir);
    KLY_EXPECT(kly_fs_exists(file));
    KLY_EXPECT_EQ_INT(kly_editor_scripts_pending(t.ed), 0); /* attached to nothing */
    KLY_EXPECT_EQ_INT(kly_entity_count(kly_editor_ecs(t.ed)), entities);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "new_source.name", NULL));
    /* a header, from the Assets panel's button */
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "assets.new_script", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "new_source.header", false));
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "new_source.name", false));
    edt_frames(&t, 2);
    edt_key(&t, KLY_KEY_A, KLY_MOD_CTRL);
    kly_editor_ui_type(t.ed, "shared_math");
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, "new_source.create", false));
    edt_frames(&t, 3);
    snprintf(file, sizeof file, "%s/Sources/scripts/shared_math.h", t.dir);
    KLY_EXPECT(kly_fs_exists(file));
    size_t n = 0;
    char *text = kly_fs_read(file, &n);
    KLY_EXPECT(text && strstr(text, "#ifndef SHARED_MATH_H") && strstr(text, "kly/script.h"));
    kly_free(text);
    char why[200];
    KLY_EXPECT(!kly_editor_new_header(t.ed, "shared_math", why, sizeof why) && strstr(why, "exists"));
    KLY_EXPECT(!kly_editor_new_header(t.ed, "9bad", why, sizeof why));
    edt_fini(&t);
}

#define MARKER_GUID 7000u

/* The same from the Inspector's UI, as the manual teaches it: Add Component
 * > New Script... keeps the popup open on a name field with the keyboard;
 * typing a name and Enter creates the script and attaches it. */
KLY_TEST(editor_new_script_from_the_add_component_menu) {
    EdT t;
    modules_editor(&t, "edmod_script_ui");
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Typed", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEntity e = kly_editor_create_entity(t.ed, "Door", kly_v3(64, 1, 64));
    KLY_REQUIRE(e != 0);
    uint64_t guid = kly_entity_guid(kly_editor_ecs(t.ed), e);
    kly_editor_select(t.ed, e);
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "inspector.add_component", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "New Script...", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "new_script_name", NULL)); /* the popup stayed open */
    edt_key(&t, KLY_KEY_A, KLY_MOD_CTRL); /* the name field has the keyboard */
    kly_editor_ui_type(t.ed, "SlidingDoor");
    edt_frames(&t, 2);
    edt_key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    char file[700];
    snprintf(file, sizeof file, "%s/Typed/scripts/SlidingDoor.c", t.dir);
    KLY_EXPECT(kly_fs_exists(file));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "new_script_name", NULL)); /* done: the popup closed */
    if (zig_runs()) {
        KLY_REQUIRE(wait_loaded(&t, KLY_SCRIPTS_MODULE, 1));
        edt_frames(&t, 2);
        KlyId id = kly_component_lookup(kly_editor_ecs(t.ed), "SlidingDoor");
        KLY_EXPECT(id != 0 && kly_has_id(kly_editor_ecs(t.ed), kly_entity_by_guid(kly_editor_ecs(t.ed), guid), id));
    }
    edt_fini(&t);
}

KLY_TEST(editor_new_script_is_built_attached_and_runs_in_play) {
    REQUIRE_ZIG();
    char root[512];
    rf_line_project(rf_dir("edmod-script", root, sizeof root));
    {   /* a plain entity for the script to move */
        size_t zn;
        char *z = rf_read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", &zn);
        KLY_REQUIRE(z != NULL);
        KlyStrBuf zb = { 0 };
        kly_sb_append_c(&zb, z);
        kly_sb_appendf(&zb, "entity %u {\n    KlyName name=\"marker\"\n"
                            "    KlyTransform { pos 20.0 1.0 20.0; rot 0.0 0.0 0.0 1.0; scale 1.0 1.0 1.0 }\n}\n", MARKER_GUID);
        rf_write(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", kly_sb_cstr(&zb));
        kly_sb_free(&zb);
        kly_free(z);
    }
    EdT t;
    modules_editor(&t, "edmod_script");
    KLY_REQUIRE(kly_editor_open_project(t.ed, root));
    KLY_REQUIRE(kly_editor_modules_wait(t.ed, MODULE_WAIT_MS));
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    KlyEntity marker = kly_entity_by_guid(ecs, MARKER_GUID);
    KLY_REQUIRE(marker != 0);
    char why[160];
    KLY_EXPECT(!kly_editor_new_script(t.ed, "9Lives", marker, why, sizeof why) && why[0]);
    KLY_EXPECT(!kly_editor_new_script(t.ed, "KlyMover", marker, why, sizeof why));
    KLY_EXPECT(!kly_editor_new_script(t.ed, "KlyTransform", marker, why, sizeof why));
    KLY_REQUIRE(kly_editor_new_script(t.ed, "Mover", marker, why, sizeof why));
    char file[700];
    snprintf(file, sizeof file, "%s/scripts/Mover.c", root);
    KLY_EXPECT(kly_fs_exists(file));
    KLY_EXPECT_EQ_INT(kly_editor_scripts_pending(t.ed), 1);
    KLY_EXPECT(!kly_editor_new_script(t.ed, "Mover", marker, why, sizeof why)); /* the file exists */
    KLY_REQUIRE(wait_loaded(&t, KLY_SCRIPTS_MODULE, 1));
    edt_frames(&t, 2);
    KlyEditorModuleInfo mi = module_info(t.ed, KLY_SCRIPTS_MODULE);
    if (!mi.loaded) fprintf(stderr, "    scripts didn't load:\n%s\n", mi.output);
    KLY_EXPECT_EQ_INT(mi.components, 1);
    KLY_EXPECT_EQ_INT(kly_editor_scripts_pending(t.ed), 0);
    KlyId mover = kly_component_lookup(ecs, "Mover");
    KLY_REQUIRE(mover != 0);
    marker = kly_entity_by_guid(ecs, MARKER_GUID);
    KLY_REQUIRE(kly_has_id(ecs, marker, mover));
    KLY_EXPECT_NEAR(field_f32(ecs, marker, "Mover", "speed"), 1.0, 0.0); /* KLY_DEFAULTS */
    KLY_EXPECT(kly_editor_unsaved(t.ed, NULL) > 0); /* the zone, with the new component */
    KlyPathList names = { 0 };
    KLY_EXPECT_EQ_INT(kly_editor_scripts(t.ed, &names), 1);
    kly_fs_list_free(&names);
    KLY_EXPECT_EQ_INT(kly_editor_problem_count(t.ed, NULL), 0);
    /* undoable */
    kly_undo_undo(kly_editor_undo_stack(t.ed));
    KLY_EXPECT(!kly_has_id(ecs, kly_entity_by_guid(ecs, MARKER_GUID), mover));
    kly_undo_redo(kly_editor_undo_stack(t.ed));
    marker = kly_entity_by_guid(ecs, MARKER_GUID);
    KLY_REQUIRE(kly_has_id(ecs, marker, mover));
    float speed = 3.0f;
    KLY_REQUIRE(kly_undo_set_field(kly_editor_undo_stack(t.ed), marker, mover, "speed", &speed));

    /* a compile error is a problem at its file:line; the loaded version stays */
    kly_thread_sleep_ms(20);
    edit_file(root, "scripts/Mover.c", "    (void)s, (void)self, (void)dt;\n}\n\n/* Every tick, after",
              "    (void)s, (void)self, (void)dt;\n    oops\n}\n\n/* Every tick, after");
    for (int i = 0; i < 3000 && !kly_editor_problem_count(t.ed, NULL); i++) {
        edt_frames(&t, 1);
        kly_editor_modules_wait(t.ed, MODULE_WAIT_MS);
        kly_thread_sleep_ms(10);
    }
    uint32_t errors = 0;
    KLY_EXPECT(kly_editor_problem_count(t.ed, &errors) >= 1 && errors >= 1);
    const KlyModuleDiagnostic *diags = NULL;
    uint32_t nd = kly_editor_module_diagnostics(t.ed, module_index(t.ed, KLY_SCRIPTS_MODULE), &diags);
    bool at_line = false;
    for (uint32_t i = 0; i < nd; i++) at_line |= strstr(diags[i].file, "Mover.c") && diags[i].line > 0;
    KLY_EXPECT(at_line);
    KLY_EXPECT(module_info(t.ed, KLY_SCRIPTS_MODULE).loaded);

    /* fixed with a real update: reloaded, the edited speed kept */
    uint32_t gen = module_info(t.ed, KLY_SCRIPTS_MODULE).generation;
    kly_thread_sleep_ms(20);
    edit_file(root, "scripts/Mover.c", "    oops\n", "    kly_transform(s)->pos.x += self->speed * dt;\n");
    KLY_REQUIRE(wait_loaded(&t, KLY_SCRIPTS_MODULE, gen + 1));
    KLY_EXPECT_EQ_INT(kly_editor_problem_count(t.ed, NULL), 0);
    marker = kly_entity_by_guid(ecs, MARKER_GUID);
    KLY_EXPECT_NEAR(field_f32(ecs, marker, "Mover", "speed"), 3.0, 0.0);
    float x0 = kly_get(ecs, marker, KlyTransform)->pos.x;
    edt_frames(&t, 5); /* edit mode: nothing runs */
    KLY_EXPECT_NEAR(kly_get(ecs, marker, KlyTransform)->pos.x, x0, 0.0);
    KLY_REQUIRE(kly_editor_save(t.ed));
    size_t n;
    char *text = rf_read_rel(root, "worlds/Main/zones/x+0000.y+0000.z+0000.kzone", &n);
    KLY_REQUIRE(text != NULL);
    KLY_EXPECT(strstr(text, "Mover speed=3.0") != NULL);
    kly_free(text);
    KlyStrBuf snap = { 0 };
    KLY_REQUIRE(kly_editor_play_snapshot(t.ed, &snap));
    KLY_EXPECT(strstr(kly_sb_cstr(&snap), "Mover speed=3.0") != NULL);
    kly_sb_free(&snap);
    edt_fini(&t);

    /* what Play runs: the runtime finds scripts/ unlisted, builds it, ticks it */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                           .build_modules = true, .engine_include = engine_headers() });
    KLY_REQUIRE(rt != NULL);
    KLY_REQUIRE(kly_runtime_module(rt, KLY_SCRIPTS_MODULE) != 0);
    kly_runtime_new_game(rt);
    KlyEcs *pe = kly_runtime_ecs(rt);
    float px0 = kly_get(pe, kly_entity_by_guid(pe, MARKER_GUID), KlyTransform)->pos.x;
    kly_runtime_run_ticks(rt, 60);
    float px1 = kly_get(pe, kly_entity_by_guid(pe, MARKER_GUID), KlyTransform)->pos.x;
    KLY_EXPECT_NEAR(px1 - px0, 3.0, 1e-3); /* 3 m/s for a second */
    kly_runtime_destroy(rt);
}

/* ---- the New Project templates play out of the box ---- */

static KlyEntity entity_named(KlyEcs *ecs, const char *name) {
    uint32_t live = kly_entity_count(ecs), seen = 0;
    for (uint32_t i = 1; seen < live && i < 1u << 20; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (!e) continue;
        seen++;
        const char *n = kly_entity_name(ecs, e);
        if (n && strcmp(n, name) == 0) return e;
    }
    return 0;
}

/* Each template, saved as New Project writes it and played headless as
 * klyto-player plays it: the player spawns at the player start and stands
 * on the floor (a static box collider), the camera rig follows it (the
 * view renders the rig's camera), crates rest on the floor, walking into
 * one pushes it and, when zig can build the project's scripts, the sample
 * Spinner turns its box. */
KLY_TEST_SLOW(editor_templates_play_out_of_the_box) {
    static const KlyEditorTemplate tpls[] = { KLY_EDITOR_TEMPLATE_FIRST_PERSON, KLY_EDITOR_TEMPLATE_THIRD_PERSON };
    bool zig = zig_runs();
    if (!zig) fprintf(stderr, "    note: zig doesn't run here (set ZIG): the Spinner script isn't built\n");
    for (uint32_t k = 0; k < KLY_ARRAY_COUNT(tpls); k++) {
        EdT t;
        edt_init(&t, k ? "template-third" : "template-first", 1280, 800, false);
        KLY_REQUIRE(kly_editor_new_project(t.ed, "Game", t.dir, tpls[k]));
        char root[600];
        snprintf(root, sizeof root, "%s/Game", t.dir);
        edt_fini(&t);
        KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = 2, .settings_path = "",
                                                               .build_modules = zig, .engine_include = engine_headers() });
        KLY_REQUIRE(rt != NULL);
        if (zig) KLY_EXPECT(kly_runtime_module(rt, KLY_SCRIPTS_MODULE) != 0);
        KlyEntity player = kly_runtime_new_game(rt);
        KLY_REQUIRE(player != 0);
        KlyEcs *ecs = kly_runtime_ecs(rt);
        /* at the start: the start's box stands on the floor (top at 0.5) */
        const KlyTransform *pt = kly_get(ecs, player, KlyTransform);
        KLY_EXPECT_NEAR(pt->pos.x, 64.0, 1e-3);
        KLY_EXPECT_NEAR(pt->pos.y, 0.5, 1e-3);
        KLY_EXPECT_NEAR(kly_get(ecs, player, KlyPlayer)->speed, k ? 4.0 : 5.0, 1e-6);
        KLY_EXPECT(kly_has(ecs, player, KlyCharacterBody));
        KlyEntity spinner = entity_named(ecs, "Spinner");
        KLY_REQUIRE(spinner != 0);
        KlyQuat spin0 = kly_get(ecs, spinner, KlyTransform)->rot;
        kly_runtime_run_ticks(rt, 180); /* three seconds */
        pt = kly_get(ecs, player, KlyTransform);
        fprintf(stderr, "    %s: player at %.3f %.3f %.3f\n", k ? "third person" : "first person", (double)pt->pos.x,
                (double)pt->pos.y, (double)pt->pos.z);
        KLY_EXPECT_NEAR(pt->pos.y, 0.5, 0.05); /* standing on the floor, not through it */
        KLY_EXPECT_EQ_INT(kly_get(ecs, player, KlyCharacterBody)->ground, 0); /* OnGround */
        /* the crates rest on the floor too */
        KlyEntity crate = entity_named(ecs, "Crate 1");
        KLY_REQUIRE(crate != 0);
        KLY_EXPECT_NEAR(kly_get(ecs, crate, KlyTransform)->pos.y, 1.0, 0.05);
        /* the camera: the rig made real, following the player */
        KlyEntity view = kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_CAMERA_GUID);
        KLY_REQUIRE(view != 0);
        KLY_EXPECT(kly_has(ecs, view, KlyCameraBrain));
        KlyQuat cam_rot;
        KLY_EXPECT(kly_runtime_view_camera_rot(rt, player, &cam_rot)); /* view 0 renders the rig's camera */
        const KlyVirtualCamera *vc = kly_get(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_VCAM_GUID), KlyVirtualCamera);
        KLY_REQUIRE(vc != NULL);
        KLY_EXPECT_EQ_U64(vc->follow, KLY_RUNTIME_PLAYER_GUID);
        KlyVec3 cp = kly_get(ecs, kly_entity_by_guid(ecs, KLY_RUNTIME_PLAYER_VCAM_GUID), KlyTransform)->pos;
        float eye = kly_v3_len(kly_v3_sub(cp, kly_v3_add(pt->pos, kly_v3(0, 1.6f, 0))));
        fprintf(stderr, "    camera %.2f m from the eyes\n", (double)eye);
        if (k) KLY_EXPECT(eye > 1.5f && eye < 6.0f); /* behind and above */
        else KLY_EXPECT(eye < 0.05f);                /* at the eyes */
        /* walking into a crate pushes it: Crate 2 put 1.5 m ahead (W walks
         * along the camera's forward on the ground), then W held for 1.5 s */
        KlyVec3 fwd = kly_quat_rotate(cam_rot, kly_v3(0, 0, -1));
        fwd.y = 0;
        fwd = kly_v3_norm(fwd);
        KlyEntity c2 = entity_named(ecs, "Crate 2");
        KLY_REQUIRE(c2 != 0);
        KlyVec3 at = kly_v3_add(kly_v3(pt->pos.x, 1.0f, pt->pos.z), kly_v3_scale(fwd, 1.5f));
        kly_get_mut(ecs, c2, KlyTransform)->pos = at; /* a teleport */
        kly_runtime_run_ticks(rt, 30);
        KlyVec3 c2_start = kly_get(ecs, c2, KlyTransform)->pos;
        rf_key(rt, KLY_KEY_W, true);
        kly_runtime_run_ticks(rt, 90);
        rf_key(rt, KLY_KEY_W, false);
        kly_runtime_run_ticks(rt, 2);
        KlyVec3 c2_end = kly_get(ecs, c2, KlyTransform)->pos;
        float pushed = kly_v3_dot(kly_v3_sub(c2_end, c2_start), fwd);
        fprintf(stderr, "    crate pushed %.2f m\n", (double)pushed);
        KLY_EXPECT(pushed > 0.5f);
        KLY_EXPECT_NEAR(c2_end.y, 1.0, 0.1); /* slid along the floor, not thrown */
        if (zig) {
            /* the Spinner script runs on its box */
            KlyQuat spin1 = kly_get(ecs, spinner, KlyTransform)->rot;
            KLY_EXPECT(fabsf(spin1.y - spin0.y) > 0.05f || fabsf(spin1.w - spin0.w) > 0.05f);
        }
        kly_runtime_destroy(rt);
    }
}
