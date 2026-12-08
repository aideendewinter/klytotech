/* Editor tests: Project Settings, worlds (New World, settings, delete,
 * pairs), the Environment panel (with wind and ocean), the Input Map panel (with key capture
 * through fed events) and character assets. Each edit is checked in the
 * file the editor writes, through undo and redo, and after reopening; the
 * last test recreates the jac example's project, world and input files the
 * way the walkthrough now does it, in the editor. */
#include "test_editor_util.h"

#include "../engine/editor/ed_internal.h"
#include "kly/assets.h"
#include "kly/ecs.h"
#include "kly/physics.h"
#include "kly/platform.h"
#include "kly/render.h"
#include "kly/runtime.h"
#include "kly/settings.h"
#include "kly/stream.h"
#include "kly/terrain.h"
#include "kly/water.h"
#include "kly/world.h"

typedef struct KlyCharBake KlyCharBake;
const KlyCharBake *ed_char_view_bake(const KlyEditor *ed, KlyEntity e, bool *pending, double *bake_ms, double *mesh_ms);

/* ---- helpers ---- */

static char *read_text(const char *root, const char *rel) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, rel);
    size_t n = 0;
    char *s = kly_fs_read(kly_sb_cstr(&p), &n);
    kly_sb_free(&p);
    return s;
}

static bool file_has(const char *root, const char *rel, const char *what) {
    char *s = read_text(root, rel);
    bool has = s && strstr(s, what) != NULL;
    if (!has) fprintf(stderr, "    (%s lacks \"%s\")\n%s\n", rel, what, s ? s : "(missing)");
    kly_free(s);
    return has;
}

static bool file_exists(const char *root, const char *rel) {
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, rel);
    bool e = kly_fs_exists(kly_sb_cstr(&p));
    kly_sb_free(&p);
    return e;
}

static uint32_t unsaved(EdT *t) {
    KlyStrBuf names = { 0 };
    uint32_t n = kly_editor_unsaved(t->ed, &names);
    if (n) fprintf(stderr, "    (unsaved: %s)\n", kly_sb_cstr(&names));
    kly_sb_free(&names);
    return n;
}

static void new_project(EdT *t, const char *name, char *root, size_t cap) {
    KLY_CHECK(kly_editor_new_project(t->ed, name, t->dir, KLY_EDITOR_TEMPLATE_EMPTY));
    edt_frames(t, 3);
    snprintf(root, cap, "%s", kly_editor_project_root(t->ed));
}

static void reopen(EdT *t, const char *root) {
    kly_editor_close_project(t->ed);
    KLY_CHECK(kly_editor_open_project(t->ed, root));
    edt_frames(t, 3);
}

/* The example's file, for comparisons. */
static char *example_text(const char *rel) {
    KlyStr tests = kly_path_dirname(kly_str(__FILE__));
    KlyStr repo = kly_path_dirname(tests);
    char root[512];
    snprintf(root, sizeof root, "%.*s%sexamples/jac", (int)repo.len, repo.ptr, repo.len ? "/" : "");
    return read_text(root, rel);
}

/* A file's top-level node as text (parsed and written back). */
static char *node_text(const char *text, const char *name) {
    KlyKdlDoc d;
    kly_kdl_init(&d);
    char *out = NULL;
    if (text && kly_kdl_parse(&d, kly_str(text))) {
        const KlyKdlNode *n = kly_kdl_child(&d.root, name);
        if (n) {
            KlyKdlNode one = *n;
            one.next = NULL;
            KlyKdlNode root = { 0 };
            root.first_child = root.last_child = &one;
            root.child_count = 1;
            KlyStrBuf t = { 0 };
            kly_kdl_write(&root, &t);
            out = kly_strdup(kly_sb_cstr(&t));
            kly_sb_free(&t);
        }
    }
    kly_kdl_free(&d);
    return out;
}

/* The first `lines` lines of a text. */
static void head(const char *text, uint32_t lines, char *out, size_t cap) {
    size_t n = 0;
    for (uint32_t l = 0; text && text[n] && l < lines; n++)
        if (text[n] == '\n') l++;
    snprintf(out, cap, "%.*s", (int)n, text ? text : "");
}

/* The walkthrough's Outdoors environment. */
static KlyEnvironmentDesc outdoors_env(void) {
    KlyEnvironmentDesc e;
    kly_environment_default(&e);
    e.exposure = 1.0f;
    e.fog = (KlyRenderFog){ .density = 0.002f, .height_falloff = 0.05f, .base_height = 0.0f, .anisotropy = 0.6f, .distance = 160.0f,
                          .albedo = e.fog.albedo, .color = e.fog.color };
    e.sky.time_of_day = 16.0f;
    e.sky.sun_azimuth = 20.0f;
    e.sky.sun_elevation = 55.0f;
    e.sky.turbidity = 2.8f;
    e.sky.sun_intensity = 1.0f;
    e.sky.ambient = 0.7f;
    e.sky.sun_direction = kly_v3(0.35f, 1.0f, 0.55f);
    e.sky.sun_tint = e.sky.zenith_tint = e.sky.horizon_tint = kly_v3(1, 1, 1);
    e.sky.ground_albedo = kly_v3(0.16f, 0.21f, 0.1f);
    e.sky.cloud_coverage = 0.32f;
    e.sky.cloud_scale = 0.75f;
    e.sky.cloud_speed = 6.0f;
    e.sky.cloud_direction = 30.0f;
    e.grading = true;
    e.grade.saturation = 1.06f;
    e.grade.contrast = 0.9f;
    e.grade.temperature = 0.12f;
    e.grade.tint = 0.02f;
    e.grade.lut_strength = 1.0f;
    e.grade.lift = kly_v3(0.012f, 0.01f, 0.016f);
    e.grade.gamma = kly_v3(1, 1, 1);
    e.grade.gain = kly_v3(1.0f, 0.99f, 0.97f);
    return e;
}

static KlyEditorWorldDesc world_desc(const char *key, uint64_t seed, KlyIVec3 cell, float overlap, const char *tileset) {
    KlyEditorWorldDesc d;
    kly_editor_world_desc_default(&d);
    d.key = key;
    d.name = key;
    d.seed = seed;
    d.cell_size = cell;
    d.overlap_m = overlap;
    d.tileset = tileset;
    return d;
}

/* ---- project settings ---- */

KLY_TEST(editor_settings_project_title_modules_start_undo_and_reopen) {
    EdT t;
    edt_init(&t, "settings_project", 1280, 800, false);
    char root[600];
    new_project(&t, "jac", root, sizeof root);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* New Project wrote the .gitignore and the default input map */
    KLY_EXPECT(file_has(root, ".gitignore", ".klyto/\n"));
    KLY_EXPECT(file_has(root, ".gitignore", "settings.user\n"));
    KLY_EXPECT(file_has(root, "input.kdl", "action \"look_x\" kind=\"axis\" clamp=#false"));
    /* title and version: one undo step each, written on save */
    KLY_EXPECT(kly_editor_set_project_title(t.ed, "Jac's First Session"));
    KLY_EXPECT(kly_editor_set_project_version(t.ed, "0.1.0"));
    KLY_EXPECT(!kly_editor_set_project_title(t.ed, ""));
    KLY_EXPECT(kly_editor_settings_error(t.ed)[0] != 0);
    KLY_EXPECT_EQ_INT(unsaved(&t), 1);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "project.kproj", "project \"Jac's First Session\" version=\"0.1.0\"\n"));
    KLY_EXPECT(kly_editor_set_project_version(t.ed, "0.2.0"));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_STR(kly_project_version(kly_editor_project(t.ed)), "0.1.0");
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_STR(kly_project_version(kly_editor_project(t.ed)), "0.2.0");
    KLY_EXPECT(kly_editor_undo(t.ed));
    /* modules: add, rename, refuse a duplicate or a bad name, remove */
    KLY_EXPECT(kly_editor_add_module(t.ed, "game"));
    KLY_EXPECT(kly_editor_add_module(t.ed, "extra"));
    KLY_EXPECT(!kly_editor_add_module(t.ed, "game"));
    KLY_EXPECT(!kly_editor_add_module(t.ed, "bad name"));
    KLY_EXPECT(kly_editor_rename_module(t.ed, "game", "jac_game"));
    KLY_EXPECT(!kly_editor_rename_module(t.ed, "extra", "jac_game"));
    KLY_EXPECT(kly_editor_remove_module(t.ed, "extra"));
    KLY_EXPECT_EQ_INT(kly_project_module_count(kly_editor_project(t.ed)), 1);
    KLY_EXPECT_STR(kly_project_module(kly_editor_project(t.ed), 0), "jac_game");
    KLY_EXPECT(kly_editor_undo(t.ed)); /* the removal */
    KLY_EXPECT_EQ_INT(kly_project_module_count(kly_editor_project(t.ed)), 2);
    KLY_EXPECT(kly_editor_redo(t.ed));
    /* the start zone: a second zone, then back */
    KlyProject *p = kly_editor_project(t.ed);
    KlyWorld *w = kly_project_world(p, "Main");
    KlyIVec3 c = kly_iv3(1, 0, 0);
    KlyZoneKey gallery = 0;
    KLY_REQUIRE(kly_world_zone_create(w, &c, 1, "Gallery", &gallery));
    KlyZoneKey hall = kly_project_start_zone(p);
    KLY_EXPECT(kly_editor_set_start_zone(t.ed, gallery));
    KLY_EXPECT_EQ_U64(kly_project_start_zone(p), gallery);
    KLY_EXPECT(!kly_editor_set_start_zone(t.ed, 12345));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_project_start_zone(p), hall);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_set_project_content(t.ed, true, false));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(file_has(root, "project.kproj", "module \"jac_game\"\n"));
    KLY_EXPECT(file_has(root, "project.kproj", "start \"w:Main/x+0001.y+0000.z+0000\"\n"));
    /* reopened: everything as set, nothing unsaved */
    reopen(&t, root);
    p = kly_editor_project(t.ed);
    KLY_EXPECT_STR(kly_project_name(p), "Jac's First Session");
    KLY_EXPECT_STR(kly_project_version(p), "0.1.0");
    KLY_EXPECT_EQ_INT(kly_project_module_count(p), 1);
    KLY_EXPECT(kly_project_content(p).nudity);
    KLY_EXPECT_EQ_U64(kly_project_start_zone(p), gallery);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    edt_fini(&t);
}

/* Project Settings > Default player settings: settings.default, made at
 * the first change, one undo step per change, written on save, read back
 * on reopening; nodes the editor doesn't know (the interface language)
 * are kept, and Play's kept options go when the defaults change. */
KLY_TEST(editor_settings_default_player_settings) {
    EdT t;
    edt_init(&t, "settings_player_defaults", 1280, 800, false);
    char root[600];
    new_project(&t, "jac", root, sizeof root);
    KlySettings *s = kly_editor_default_settings(t.ed);
    KLY_REQUIRE(s);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0); /* no file until a change */
    char *none = read_text(root, KLY_SETTINGS_DEFAULT_FILE);
    KLY_EXPECT(none == NULL);
    kly_free(none);
    /* Play's options, kept from an earlier session */
    char play[700];
    snprintf(play, sizeof play, "%s/.klyto/settings.user", root);
    KlyStrBuf dir = { 0 };
    kly_path_join(&dir, root, ".klyto");
    kly_fs_mkdirs(kly_sb_cstr(&dir));
    kly_sb_free(&dir);
    KLY_REQUIRE(kly_fs_write(play, "settings version=1 preset=\"low\"\n", 32));
    KLY_EXPECT(kly_editor_set_default_setting(t.ed, "display.fov", "100"));
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 100.0, 1e-9);
    KLY_EXPECT(!kly_fs_exists(play));
    KLY_EXPECT(!kly_editor_set_default_setting(t.ed, "no.such.setting", "1"));
    KLY_EXPECT(!kly_editor_set_default_setting(t.ed, "display.vsync", "maybe"));
    KLY_EXPECT_EQ_INT(unsaved(&t), 1);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, KLY_SETTINGS_DEFAULT_FILE, "display.fov 100.0"));
    /* the preset: one undo step, undone and redone */
    KLY_EXPECT(kly_editor_set_default_preset(t.ed, "low"));
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_LOW);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_settings_preset(s) != KLY_PRESET_LOW);
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 100.0, 1e-9);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_INT(kly_settings_preset(s), KLY_PRESET_LOW);
    KLY_EXPECT(kly_editor_set_default_setting(t.ed, "render.shadows.quality", "medium"));
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.shadows.quality"), "medium");
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, KLY_SETTINGS_DEFAULT_FILE, "preset=\"custom\""));
    KLY_EXPECT(file_has(root, KLY_SETTINGS_DEFAULT_FILE, "render.shadows.quality \"medium\""));
    /* a node the editor doesn't know, written by hand */
    char *text = read_text(root, KLY_SETTINGS_DEFAULT_FILE);
    KLY_REQUIRE(text);
    KlyStrBuf more = { 0 };
    kly_sb_append_c(&more, text);
    kly_sb_append_c(&more, "interface.language \"fr\"\n");
    kly_free(text);
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, KLY_SETTINGS_DEFAULT_FILE);
    KLY_REQUIRE(kly_fs_write(kly_sb_cstr(&p), more.data, more.len));
    kly_sb_free(&p);
    kly_sb_free(&more);
    reopen(&t, root);
    s = kly_editor_default_settings(t.ed);
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 100.0, 1e-9);
    KLY_EXPECT_STR(kly_setting_get_enum(s, "render.shadows.quality"), "medium");
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(kly_editor_set_default_setting(t.ed, "display.vsync", "false"));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, KLY_SETTINGS_DEFAULT_FILE, "display.vsync #false"));
    KLY_EXPECT(file_has(root, KLY_SETTINGS_DEFAULT_FILE, "interface.language \"fr\""));
    /* the runtime starts its players there */
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .workers = KLY_RUNTIME_NO_THREADS,
                                                           .settings_path = "" });
    KLY_REQUIRE(rt);
    KLY_EXPECT_NEAR(kly_setting_get_float(kly_runtime_settings(rt), "display.fov"), 100.0, 1e-9);
    KLY_EXPECT(!kly_setting_get_bool(kly_runtime_settings(rt), "display.vsync"));
    kly_runtime_destroy(rt);
    /* back to the engine's, and undone */
    KLY_EXPECT(kly_editor_reset_default_settings(t.ed));
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 90.0, 1e-9);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_NEAR(kly_setting_get_float(s, "display.fov"), 100.0, 1e-9);
    edt_fini(&t);
}

/* An unknown project node survives the editor's rewrite. */
KLY_TEST(editor_settings_project_keeps_unknown_nodes) {
    EdT t;
    edt_init(&t, "settings_unknown", 1280, 800, false);
    char root[600];
    new_project(&t, "Keep", root, sizeof root);
    char *kp = read_text(root, "project.kproj");
    KLY_REQUIRE(kp != NULL);
    KlyStrBuf more = { 0 };
    kly_sb_append_c(&more, kp);
    kly_sb_append_c(&more, "studio \"Example\" {\n    note \"kept\"\n}\n");
    KlyStrBuf p = { 0 };
    kly_path_join(&p, root, "project.kproj");
    kly_fs_write(kly_sb_cstr(&p), more.data, more.len);
    kly_free(kp);
    kly_sb_free(&more);
    kly_sb_free(&p);
    reopen(&t, root);
    KLY_EXPECT(kly_editor_set_project_version(t.ed, "2.0"));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "project.kproj", "version=\"2.0\""));
    KLY_EXPECT(file_has(root, "project.kproj", "studio \"Example\" {\n    note \"kept\"\n}\n"));
    edt_fini(&t);
}

/* Streaming settings: one undo step, written to project.kproj only where
 * they differ from the defaults, and what the game's streamer uses. */
KLY_TEST(editor_settings_project_streaming) {
    EdT t;
    edt_init(&t, "settings_streaming", 1280, 800, true);
    char root[600];
    new_project(&t, "Stream", root, sizeof root);
    KlyProject *p = kly_editor_project(t.ed);
    KlyProjectStreaming st = kly_project_streaming(p);
    KLY_EXPECT_EQ_INT(st.max_inflight, 0);
    st.prediction_s = 1.5f;
    st.view_distance_m = 1024.0f;
    st.fade_s = -1.0f; /* instant */
    st.max_inflight = 2;
    st.budget_full_mb = 256;
    KLY_EXPECT(kly_editor_set_project_streaming(t.ed, &st));
    KlyProjectStreaming bad = st;
    bad.hlod_error_m = -3.0f;
    KLY_EXPECT(!kly_editor_set_project_streaming(t.ed, &bad));
    KLY_EXPECT(kly_editor_settings_error(t.ed)[0] != 0);
    KLY_EXPECT_EQ_INT(kly_project_streaming(p).max_inflight, 2);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_project_streaming(p).max_inflight, 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "project.kproj",
                        "streaming prediction=1.5 view-distance=1024.0 fade=-1.0 max-loads=2 budget-full=256\n"));
    /* the panel shows them */
    kly_editor_show_panel(t.ed, "Project Settings", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Look-ahead", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Full budget", NULL));
    /* reopened, and in a game */
    reopen(&t, root);
    st = kly_project_streaming(kly_editor_project(t.ed));
    KLY_EXPECT(st.prediction_s == 1.5f && st.fade_s == -1.0f && st.budget_full_mb == 256);
    KlyRuntime *rt = kly_runtime_create(&(KlyRuntimeDesc){ .project_path = root, .settings_path = "" });
    KLY_REQUIRE(rt != NULL);
    const KlyStreamDesc *sd = kly_stream_desc(kly_runtime_streamer(rt));
    KLY_EXPECT(sd->prediction_s == 1.5f && sd->view_distance_m == 1024.0f && sd->fade_s == -1.0f);
    KLY_EXPECT_EQ_INT(sd->max_inflight, 2);
    KLY_EXPECT_EQ_U64(sd->budget_full, 256ull << 20);
    KLY_EXPECT(sd->hlod_error_m == 1.0 && sd->sse_threshold_px == 2.0f); /* defaults */
    kly_runtime_destroy(rt);
    edt_fini(&t);
}

/* ---- worlds ---- */

KLY_TEST(editor_settings_world_settings_write_the_world_file) {
    EdT t;
    edt_init(&t, "settings_world", 1280, 800, false);
    char root[600];
    new_project(&t, "Grid", root, sizeof root);
    KlyEditorWorldDesc d;
    KLY_REQUIRE(kly_editor_world_desc(t.ed, "Main", &d));
    KLY_EXPECT_EQ_INT(d.cell_size.x, 128);
    KlyEditorWorldDesc nd = world_desc("Main", 1, kly_iv3(32, 16, 32), 4.0f, NULL);
    /* refused: not powers of two; an overlap past half the smallest side */
    KlyEditorWorldDesc bad = nd;
    bad.cell_size = kly_iv3(30, 16, 32);
    KLY_EXPECT(!kly_editor_set_world(t.ed, "Main", &bad));
    bad = nd;
    bad.overlap_m = 9.0f;
    KLY_EXPECT(!kly_editor_set_world(t.ed, "Main", &bad));
    KLY_EXPECT(strstr(kly_editor_settings_error(t.ed), "overlap") != NULL);
    KLY_EXPECT(kly_editor_set_world(t.ed, "Main", &nd));
    KLY_EXPECT_EQ_INT(kly_world_cell_size(kly_editor_world(t.ed)).x, 32);
    KLY_EXPECT_EQ_INT(unsaved(&t), 1);
    KLY_EXPECT(kly_editor_save(t.ed));
    char *text = read_text(root, "worlds/Main/Main.kworld"), *ex = example_text("worlds/Main/Main.kworld");
    char a[256], b[256];
    head(text, 4, a, sizeof a);
    head(ex, 4, b, sizeof b);
    KLY_EXPECT_STR(a, b); /* world "Main" name="Main" seed=1, cell-size 32 16 32, overlap 4.0, hlod-levels 4 */
    kly_free(text);
    kly_free(ex);
    /* undo and redo, then reopened */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_world_cell_size(kly_editor_world(t.ed)).x, 128);
    KLY_EXPECT_NEAR(kly_world_overlap(kly_editor_world(t.ed)), 16.0, 1e-6);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT_EQ_U64(kly_world_seed(kly_editor_world(t.ed)), 1);
    reopen(&t, root);
    KLY_EXPECT_EQ_INT(kly_world_cell_size(kly_editor_world(t.ed)).y, 16);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* a display name only: the key and its zone keys stay */
    KlyZoneKey start = kly_project_start_zone(kly_editor_project(t.ed));
    KLY_REQUIRE(kly_editor_world_desc(t.ed, "Main", &d));
    d.name = "Interior";
    KLY_EXPECT(kly_editor_set_world(t.ed, "Main", &d));
    KLY_EXPECT_STR(kly_world_display_name(kly_editor_world(t.ed)), "Interior");
    KLY_EXPECT_EQ_U64(kly_project_start_zone(kly_editor_project(t.ed)), start);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "worlds/Main/Main.kworld", "world \"Main\" name=\"Interior\" seed=1\n"));
    edt_fini(&t);
}

KLY_TEST(editor_settings_new_world_then_paint_a_zone) {
    EdT t;
    edt_init(&t, "settings_newworld", 1280, 800, false);
    char root[600];
    new_project(&t, "Outside", root, sizeof root);
    KlyEditorWorldDesc d = world_desc("Outdoors", 8, kly_iv3(64, 32, 64), 16.0f, "terrain");
    KlyEditorWorldDesc bad = d;
    bad.key = "Main";
    KLY_EXPECT(!kly_editor_new_world(t.ed, &bad)); /* taken */
    bad.key = "9lives";
    KLY_EXPECT(!kly_editor_new_world(t.ed, &bad)); /* not a key */
    KLY_REQUIRE(kly_editor_new_world(t.ed, &d));
    KlyProject *p = kly_editor_project(t.ed);
    KLY_EXPECT_EQ_INT(kly_project_world_count(p), 2);
    KLY_EXPECT(kly_editor_world(t.ed) == kly_project_world(p, "Outdoors")); /* it opens */
    KLY_EXPECT(kly_editor_active_is_implicit(t.ed));
    /* the environment, live and one undo step */
    KlyEnvironmentDesc env = outdoors_env();
    KLY_EXPECT(kly_editor_set_environment(t.ed, "Outdoors", &env));
    KlyEnvironmentDesc back;
    KLY_EXPECT(kly_editor_environment(t.ed, "Outdoors", &back));
    KLY_EXPECT_NEAR(back.exposure, 1.0, 1e-6);
    edt_frames(&t, 2);
    /* a terrain stroke in the empty cell creates the Meadow's zone */
    KlyTerrainBrush raise = { .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 8, .strength = 1, .hardness = 0.3f };
    KlyVec2 pts[2] = { { 20, 20 }, { 40, 30 } };
    uint32_t blocked = 0;
    KLY_EXPECT(kly_editor_terrain_stroke(t.ed, &raise, pts, 2, &blocked) > 0);
    KLY_EXPECT(!kly_editor_active_is_implicit(t.ed));
    KLY_EXPECT_EQ_INT(kly_world_zone_count(kly_project_world(p, "Outdoors")), 1);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(file_has(root, "project.kproj", "world \"Main\"\nworld \"Outdoors\"\n"));
    char *text = read_text(root, "worlds/Outdoors/Outdoors.kworld"), *ex = example_text("worlds/Outdoors/Outdoors.kworld");
    char a[512], b[512];
    head(text, 5, a, sizeof a);
    head(ex, 5, b, sizeof b);
    KLY_EXPECT_STR(a, b); /* world, cell-size, overlap, hlod-levels, tileset "terrain" */
    char *ea = node_text(text, "environment"), *eb = node_text(ex, "environment");
    KLY_EXPECT(ea && eb);
    if (ea && eb) KLY_EXPECT_STR(ea, eb);
    kly_free(ea);
    kly_free(eb);
    kly_free(text);
    kly_free(ex);
    KLY_EXPECT(file_exists(root, "worlds/Outdoors/zones/x+0000.y+0000.z+0000.kzone"));
    KLY_EXPECT(kly_fs_is_dir(kly_editor_project_root(t.ed)));
    /* reopened, the world, its zone and its terrain are back */
    reopen(&t, root);
    p = kly_editor_project(t.ed);
    KlyWorld *ow = kly_project_world(p, "Outdoors");
    KLY_REQUIRE(ow != NULL);
    KLY_EXPECT_EQ_U64(kly_world_seed(ow), 8);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(ow), 1);
    KLY_EXPECT(file_exists(root, "worlds/Outdoors/terrain/x+0000.z+0000.kterr"));
    KLY_EXPECT(kly_editor_set_active_zone(t.ed, "Outdoors", kly_iv3(0, 0, 0)));
    edt_frames(&t, 1);
    kly_editor_show_panel(t.ed, "Terrain", true); /* the panel loads the editable columns */
    edt_frames(&t, 2);
    KLY_EXPECT(kly_terrain_tile_count(kly_editor_terrain(t.ed)) > 0);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    edt_fini(&t);
}

/* Wind and ocean: each set one undo step, read back as set, written to
 * the world file, undone node by node and back after reopening. */
KLY_TEST(editor_settings_wind_and_ocean_round_trip_and_undo) {
    EdT t;
    edt_init(&t, "settings_water", 1280, 800, false);
    char root[600];
    new_project(&t, "Coast", root, sizeof root);
    KlyWindDesc wind;
    KlyOceanDesc ocean;
    KLY_EXPECT(!kly_editor_wind(t.ed, "Main", &wind)); /* none yet: the defaults */
    KLY_EXPECT(!kly_editor_ocean(t.ed, "Main", &ocean));
    KLY_EXPECT(!ocean.enabled);
    KLY_EXPECT(!kly_editor_set_wind(t.ed, "Nowhere", &wind));
    wind.speed = 8;
    wind.direction = 90;
    wind.gusts = 0.6f;
    KLY_EXPECT(kly_editor_set_wind(t.ed, "Main", &wind));
    kly_ocean_default(&ocean);
    ocean.enabled = true;
    ocean.level = -1.5;
    ocean.wave_scale = 0.5f;
    ocean.tide_x = 40;
    ocean.look.clarity = 9;
    ocean.look.shallow_color = kly_v3(0.2f, 0.5f, 0.45f);
    KLY_EXPECT(kly_editor_set_ocean(t.ed, "Main", &ocean));
    KlyWindDesc wb;
    KlyOceanDesc ob;
    KLY_EXPECT(kly_editor_wind(t.ed, "Main", &wb));
    KLY_EXPECT(ed_wind_same(&wb, &wind));
    KLY_EXPECT(kly_editor_ocean(t.ed, "Main", &ob));
    KLY_EXPECT(ed_ocean_same(&ob, &ocean));
    edt_frames(&t, 2); /* the viewport draws the ocean */
    /* undo the ocean, then the wind; redo both */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_editor_ocean(t.ed, "Main", &ob));
    KLY_EXPECT(kly_editor_wind(t.ed, "Main", &wb));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(!kly_editor_wind(t.ed, "Main", &wb));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_ocean(t.ed, "Main", &ob));
    KLY_EXPECT(ed_ocean_same(&ob, &ocean));
    /* written to the world file, and back after reopening */
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "worlds/Main/Main.kworld", "\nwind "));
    KLY_EXPECT(file_has(root, "worlds/Main/Main.kworld", "\nocean "));
    reopen(&t, root);
    KLY_EXPECT(kly_editor_wind(t.ed, "Main", &wb));
    KLY_EXPECT(ed_wind_same(&wb, &wind));
    KLY_EXPECT(kly_editor_ocean(t.ed, "Main", &ob));
    KLY_EXPECT(ed_ocean_same(&ob, &ocean));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* removing: one step each, undone */
    KLY_EXPECT(kly_editor_set_ocean(t.ed, "Main", NULL));
    KLY_EXPECT(!kly_editor_ocean(t.ed, "Main", &ob));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_editor_ocean(t.ed, "Main", &ob));
    edt_fini(&t);
}

/* One wind: World Settings > Terrain uses its own wind direction only
 * while the world has no Environment > Wind, then shows that wind's (the
 * terrain's settings stay as saved), and both panels say which drives. */
KLY_TEST(editor_settings_terrain_wind_is_driven_by_the_environment_wind) {
    EdT t;
    edt_init(&t, "settings_one_wind", 1280, 1000, false);
    char root[600];
    new_project(&t, "Breeze", root, sizeof root);
    KLY_EXPECT(kly_editor_show_panel(t.ed, "World Settings", true));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.wind_strength", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "terrain.wind_direction", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "No Environment > Wind: foliage sways by Foliage sway and Wind direction.", NULL));
    KlyWindDesc wind;
    KLY_EXPECT(!kly_editor_wind(t.ed, "Main", &wind));
    wind.speed = 7;
    wind.direction = 120;
    KLY_EXPECT(kly_editor_set_wind(t.ed, "Main", &wind));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Foliage sways in the world's wind: Environment > Wind.", NULL));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "No Environment > Wind: foliage sways by Foliage sway and Wind direction.", NULL));
    KlyTerrainSettings ts;
    KLY_REQUIRE(kly_editor_terrain_settings(t.ed, "Main", &ts));
    KLY_EXPECT_NEAR(ts.wind.strength, 1.0, 1e-6);
    KLY_EXPECT_NEAR(ts.wind.direction_deg, 0.0, 1e-6);
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Environment", true));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "The world's one wind: waves, hair and foliage (World Settings > Terrain > Foliage sway scales how much).", NULL));
    edt_fini(&t);
}

/* Fog albedo and light are automatic while zero: the pickers show the
 * automatic values (switching automatic off keeps them), switching it on
 * again goes back. */
KLY_TEST(editor_settings_environment_fog_colours_show_their_automatic_values) {
    EdT t;
    edt_init(&t, "settings_fog_auto", 1280, 1000, false);
    char root[600];
    new_project(&t, "Mist", root, sizeof root);
    KlyEnvironmentDesc env;
    kly_environment_default(&env);
    env.celestial.enabled = false;
    env.fog = (KlyRenderFog){ .density = 0.004f, .anisotropy = 0.6f, .distance = 120.0f };
    KLY_EXPECT(kly_editor_set_environment(t.ed, "Main", &env));
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Environment", true));
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_scroll_to(&t, "Automatic fog albedo"));
    KLY_EXPECT(edt_click(&t, "Automatic fog albedo", false));
    edt_frames(&t, 3);
    KlyEnvironmentDesc back;
    KLY_REQUIRE(kly_editor_environment(t.ed, "Main", &back));
    KLY_EXPECT_NEAR(back.fog.albedo.x, 0.9, 1e-6);
    KLY_EXPECT_NEAR(back.fog.albedo.z, 0.9, 1e-6);
    KLY_EXPECT_NEAR(kly_v3_len2(back.fog.color), 0.0, 1e-12); /* the light stays automatic */
    KLY_REQUIRE(edt_scroll_to(&t, "Automatic fog light"));
    KLY_EXPECT(edt_click(&t, "Automatic fog light", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_environment(t.ed, "Main", &back));
    KlySkyModel m;
    kly_sky_model(&back.sky, &m);
    KLY_EXPECT(kly_v3_len2(m.fog) > 0);
    KLY_EXPECT_NEAR(back.fog.color.x, m.fog.x, 1e-5);
    KLY_EXPECT_NEAR(back.fog.color.y, m.fog.y, 1e-5);
    KLY_EXPECT_NEAR(back.fog.color.z, m.fog.z, 1e-5);
    /* back to automatic */
    KLY_REQUIRE(edt_scroll_to(&t, "Automatic fog albedo"));
    KLY_EXPECT(edt_click(&t, "Automatic fog albedo", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(kly_editor_environment(t.ed, "Main", &back));
    KLY_EXPECT_NEAR(kly_v3_len2(back.fog.albedo), 0.0, 1e-12);
    KLY_EXPECT(kly_v3_len2(back.fog.color) > 0);
    edt_fini(&t);
}

/* Suns, moons and stars: the preview's date and time is text in the panel,
 * not only a tooltip. */
KLY_TEST(editor_settings_environment_preview_date_is_shown) {
    EdT t;
    edt_init(&t, "settings_preview_date", 1280, 1000, false);
    char root[600];
    new_project(&t, "Dawn", root, sizeof root);
    KlyEnvironmentDesc env;
    kly_environment_default(&env);
    kly_celestial_earth(&env.celestial, 51.5, 0.0, 2024, 6, 21, 12.0);
    env.celestial.enabled = true;
    KLY_EXPECT(kly_editor_set_environment(t.ed, "Main", &env));
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Environment", true));
    edt_frames(&t, 4);
    KlyEditorRect r;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "env.preview_date", &r));
    KLY_EXPECT(r.w > 60.0f); /* "Year 2024, ..." */
    edt_fini(&t);
}

KLY_TEST(editor_settings_new_world_undo_and_delete_to_trash) {
    EdT t;
    edt_init(&t, "settings_delete", 1280, 800, false);
    char root[600];
    new_project(&t, "Trash", root, sizeof root);
    KlyEditorWorldDesc d = world_desc("Extra", 2, kly_iv3(64, 32, 64), 8.0f, NULL);
    KLY_REQUIRE(kly_editor_new_world(t.ed, &d));
    KlyProject *p = kly_editor_project(t.ed);
    /* undo removes it (and goes back to Main), redo brings it back */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_project_world(p, "Extra") == NULL);
    KLY_EXPECT(kly_editor_world(t.ed) == kly_project_world(p, "Main"));
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_project_world(p, "Extra") != NULL);
    KlyIVec3 c = kly_iv3(0, 0, 0);
    KLY_REQUIRE(kly_world_zone_create(kly_project_world(p, "Extra"), &c, 1, "Room", NULL));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_exists(root, "worlds/Extra/Extra.kworld"));
    /* deleting: gone from the project now, the folder goes at the save */
    KLY_EXPECT(!kly_editor_delete_world(t.ed, "Nope"));
    KLY_EXPECT(kly_editor_delete_world(t.ed, "Extra"));
    KLY_EXPECT(kly_project_world(p, "Extra") == NULL);
    KLY_EXPECT(unsaved(&t) >= 1);
    KLY_EXPECT(!kly_editor_delete_world(t.ed, "Main")); /* the last one */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_project_world(p, "Extra") != NULL);
    KLY_EXPECT_EQ_INT(kly_world_zone_count(kly_project_world(p, "Extra")), 1);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(!file_exists(root, "worlds/Extra"));
    KLY_EXPECT(file_exists(root, ".klyto/trash/worlds-Extra-0/Extra.kworld"));
    char *kp = read_text(root, "project.kproj");
    KLY_EXPECT(kp && !strstr(kp, "Extra"));
    kly_free(kp);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    /* the key is free again */
    KLY_EXPECT(kly_editor_new_world(t.ed, &d));
    reopen(&t, root); /* not saved: gone */
    KLY_EXPECT(kly_project_world(kly_editor_project(t.ed), "Extra") == NULL);
    edt_fini(&t);
}

KLY_TEST(editor_settings_pair_worlds_share_a_cell_size) {
    EdT t;
    edt_init(&t, "settings_pair", 1280, 800, false);
    char root[600];
    new_project(&t, "Pairs", root, sizeof root);
    KlyEditorWorldDesc d = world_desc("Spirit", 3, kly_iv3(32, 16, 32), 4.0f, NULL);
    KLY_REQUIRE(kly_editor_new_world(t.ed, &d));
    KLY_EXPECT(!kly_editor_pair_worlds(t.ed, "Main", "Spirit", false)); /* 128 x 64 x 128 vs 32 x 16 x 32 */
    KLY_EXPECT(strstr(kly_editor_settings_error(t.ed), "cell size") != NULL);
    KlyEditorWorldDesc m = world_desc("Main", 1, kly_iv3(32, 16, 32), 4.0f, NULL);
    KLY_EXPECT(kly_editor_set_world(t.ed, "Main", &m));
    KLY_EXPECT(kly_editor_pair_worlds(t.ed, "Main", "Spirit", false));
    KLY_EXPECT(!kly_editor_pair_worlds(t.ed, "Main", "Spirit", false)); /* already */
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "project.kproj", "world \"Main\"\nworld \"Spirit\"\npair \"Main\" \"Spirit\" mirror=\"prefetch\"\n"));
    /* a paired world's cell size takes its partner along (one undo step) */
    m.cell_size = kly_iv3(64, 16, 64);
    KLY_EXPECT(kly_editor_set_world(t.ed, "Main", &m));
    KlyProject *p = kly_editor_project(t.ed);
    KLY_EXPECT_EQ_INT(kly_world_cell_size(kly_project_world(p, "Spirit")).x, 64);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_world_cell_size(kly_project_world(p, "Spirit")).x, 32);
    KLY_EXPECT_EQ_INT(kly_world_cell_size(kly_project_world(p, "Main")).x, 32);
    KLY_EXPECT(kly_editor_unpair_world(t.ed, "Spirit"));
    KLY_EXPECT_EQ_INT(kly_project_pair_count(p), 0);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_project_pair_count(p), 1);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    reopen(&t, root);
    KLY_EXPECT_EQ_INT(kly_project_pair_count(kly_editor_project(t.ed)), 1);
    edt_fini(&t);
}

/* ---- input ---- */

static KlyEvent key_ev(KlyEventType type, KlyKey k) {
    KlyEvent e = { .type = type };
    e.key.key = k;
    return e;
}

KLY_TEST(editor_settings_input_map_capture_and_edit) {
    EdT t;
    edt_init(&t, "settings_input", 1280, 800, false);
    char root[600];
    new_project(&t, "Controls", root, sizeof root);
    const KlyInputMap *m = kly_editor_input_map(t.ed);
    KLY_REQUIRE(m != NULL);
    uint32_t jump = kly_input_map_find(m, "jump");
    KLY_REQUIRE(jump != KLY_ACTION_NONE);
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(m, jump), 2);
    /* capture: the next key the editor gets becomes a binding, and doesn't reach the UI */
    KLY_EXPECT(kly_editor_input_capture(t.ed, jump, 2));
    KLY_EXPECT(kly_editor_input_capturing(t.ed));
    edt_frames(&t, 1);
    KlyEvent e = key_ev(KLY_EVENT_KEY_DOWN, KLY_KEY_J);
    kly_editor_feed(t.ed, &e);
    e.type = KLY_EVENT_KEY_UP;
    kly_editor_feed(t.ed, &e);
    edt_frames(&t, 1);
    KLY_EXPECT(!kly_editor_input_capturing(t.ed));
    m = kly_editor_input_map(t.ed);
    KLY_REQUIRE(kly_input_map_binding_count(m, jump) == 3);
    KlyBinding b = kly_input_map_binding(m, jump, 2);
    KLY_EXPECT_EQ_INT(b.source, KLY_BIND_KEY);
    KLY_EXPECT_EQ_INT(b.code, KLY_KEY_J);
    /* Escape cancels */
    KLY_EXPECT(kly_editor_input_capture(t.ed, jump, 3));
    edt_frames(&t, 1);
    e = key_ev(KLY_EVENT_KEY_DOWN, KLY_KEY_ESCAPE);
    kly_editor_feed(t.ed, &e);
    edt_frames(&t, 1);
    KLY_EXPECT(!kly_editor_input_capturing(t.ed));
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(kly_editor_input_map(t.ed), jump), 3);
    /* a gamepad stick past half way replaces a binding's control, keeping its settings */
    uint32_t mx = kly_input_map_find(kly_editor_input_map(t.ed), "move_x");
    KLY_EXPECT(kly_editor_input_capture(t.ed, mx, 2));
    edt_frames(&t, 1);
    KlyEvent g = { .type = KLY_EVENT_GAMEPAD_AXIS };
    g.gamepad.button = KLY_PAD_RIGHT_X;
    g.gamepad.value = 0.2f; /* resting: ignored */
    kly_editor_feed(t.ed, &g);
    edt_frames(&t, 1);
    KLY_EXPECT(kly_editor_input_capturing(t.ed));
    g.gamepad.value = 0.9f;
    kly_editor_feed(t.ed, &g);
    edt_frames(&t, 1);
    KLY_EXPECT(!kly_editor_input_capturing(t.ed));
    b = kly_input_map_binding(kly_editor_input_map(t.ed), mx, 2);
    KLY_EXPECT_EQ_INT(b.source, KLY_BIND_GAMEPAD_AXIS);
    KLY_EXPECT_EQ_INT(b.code, KLY_PAD_RIGHT_X);
    KLY_EXPECT_NEAR(b.deadzone, 0.2, 1e-6);
    /* actions: add, rename, axis settings, remove */
    uint32_t crouch = kly_editor_input_add_action(t.ed, "crouch", KLY_ACTION_BUTTON);
    KLY_REQUIRE(crouch != KLY_ACTION_NONE);
    KLY_EXPECT(kly_editor_input_add_action(t.ed, "crouch", KLY_ACTION_BUTTON) == KLY_ACTION_NONE);
    KlyBinding c = { .source = KLY_BIND_KEY, .code = KLY_KEY_C, .gamepad = -1, .scale = 1, .threshold = 0.5f };
    KLY_EXPECT(kly_editor_input_add_binding(t.ed, crouch, &c));
    KLY_EXPECT(kly_editor_input_rename_action(t.ed, crouch, "duck"));
    uint32_t lx = kly_input_map_find(kly_editor_input_map(t.ed), "look_x");
    KLY_EXPECT(kly_editor_input_set_action(t.ed, lx, KLY_ACTION_AXIS, true));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "input.kdl", "action \"jump\" kind=\"button\" {\n    key \"Space\"\n    gamepad-button \"south\"\n    key \"J\"\n}\n"));
    KLY_EXPECT(file_has(root, "input.kdl", "action \"duck\" kind=\"button\" {\n    key \"C\"\n}\n"));
    KLY_EXPECT(file_has(root, "input.kdl", "gamepad-axis \"right_x\" deadzone=0.2"));
    KLY_EXPECT(file_has(root, "input.kdl", "action \"look_x\" kind=\"axis\" {"));
    /* undo all the way back to the default map: the file's text again */
    for (int i = 0; i < 6; i++) KLY_EXPECT(kly_editor_undo(t.ed));
    KlyStrBuf now = { 0 };
    KLY_EXPECT(ed_input_text(t.ed, &now));
    char *ex = example_text("input.kdl");
    KLY_EXPECT(ex != NULL);
    if (ex) KLY_EXPECT_STR(kly_sb_cstr(&now), ex);
    kly_free(ex);
    kly_sb_free(&now);
    KLY_EXPECT(kly_editor_input_remove_action(t.ed, kly_input_map_find(kly_editor_input_map(t.ed), "move_y")));
    KLY_EXPECT(kly_editor_save(t.ed));
    reopen(&t, root);
    KLY_EXPECT(kly_input_map_find(kly_editor_input_map(t.ed), "move_y") == KLY_ACTION_NONE);
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    edt_fini(&t);
}

/* Through the panel: Capture binding is a button, the key comes as an event. */
KLY_TEST(editor_settings_input_panel_capture_button) {
    EdT t;
    edt_init(&t, "settings_input_ui", 1280, 800, false);
    char root[600];
    new_project(&t, "ControlsUi", root, sizeof root);
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Input Map", true));
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_click(&t, "input.jump.capture", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_input_capturing(t.ed));
    edt_key(&t, KLY_KEY_K, 0);
    edt_frames(&t, 2);
    KLY_EXPECT(!kly_editor_input_capturing(t.ed));
    const KlyInputMap *m = kly_editor_input_map(t.ed);
    uint32_t jump = kly_input_map_find(m, "jump");
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(m, jump), 3);
    KLY_EXPECT_EQ_INT(kly_input_map_binding(m, jump, 2).code, KLY_KEY_K);
    edt_fini(&t);
}

/* Mouse motion past the capture distance becomes a mouse-axis binding: the
 * larger direction wins, small motion doesn't capture. */
KLY_TEST(editor_settings_input_map_capture_mouse_motion) {
    EdT t;
    edt_init(&t, "settings_input_motion", 1280, 800, false);
    char root[600];
    new_project(&t, "ControlsMotion", root, sizeof root);
    uint32_t lx = kly_input_map_find(kly_editor_input_map(t.ed), "look_x");
    KLY_REQUIRE(lx != KLY_ACTION_NONE);
    uint32_t n = kly_input_map_binding_count(kly_editor_input_map(t.ed), lx);
    KLY_EXPECT(kly_editor_input_capture(t.ed, lx, n));
    edt_frames(&t, 1);
    KlyEvent m = { .type = KLY_EVENT_MOUSE_MOTION };
    m.motion.x = 600;
    m.motion.y = 400;
    m.motion.dx = 10;
    m.motion.dy = 3;
    kly_editor_feed(t.ed, &m); /* a stray move: not yet */
    edt_frames(&t, 1);
    KLY_EXPECT(kly_editor_input_capturing(t.ed));
    for (int i = 0; i < 8; i++) {
        m.motion.dx = 0;
        m.motion.dy = -20; /* up, well past the distance */
        kly_editor_feed(t.ed, &m);
    }
    edt_frames(&t, 1);
    KLY_EXPECT(!kly_editor_input_capturing(t.ed));
    const KlyInputMap *map = kly_editor_input_map(t.ed);
    KLY_REQUIRE(kly_input_map_binding_count(map, lx) == n + 1);
    KlyBinding b = kly_input_map_binding(map, lx, n);
    KLY_EXPECT_EQ_INT(b.source, KLY_BIND_MOUSE_AXIS);
    KLY_EXPECT_EQ_INT(b.code, 1);   /* y */
    KLY_EXPECT(b.scale < 0);        /* moved up */
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "input.kdl", "mouse-axis \"y\""));
    /* one undo step */
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(kly_editor_input_map(t.ed), lx), n);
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

/* The action header's menu says Remove action (not Remove component), and
 * Reset to defaults puts the default bindings back (none for a new
 * action); each is one undo step. */
KLY_TEST(editor_settings_input_map_remove_and_reset_action) {
    EdT t;
    edt_init(&t, "settings_input_reset", 1280, 800, false);
    char root[600];
    new_project(&t, "ControlsReset", root, sizeof root);
    uint32_t jump = kly_input_map_find(kly_editor_input_map(t.ed), "jump");
    KLY_REQUIRE(jump != KLY_ACTION_NONE);
    KlyBinding def0 = kly_input_map_binding(kly_editor_input_map(t.ed), jump, 0);
    /* edit jump: a third binding, the first one removed */
    KlyBinding k = { .source = KLY_BIND_KEY, .code = KLY_KEY_J, .gamepad = -1, .scale = 1, .threshold = 0.5f };
    KLY_EXPECT(kly_editor_input_add_binding(t.ed, jump, &k));
    KLY_EXPECT(kly_editor_input_remove_binding(t.ed, jump, 0));
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(kly_editor_input_map(t.ed), jump), 2);
    /* API */
    KLY_EXPECT(kly_editor_input_reset_action(t.ed, jump));
    const KlyInputMap *m = kly_editor_input_map(t.ed);
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(m, jump), 2);
    KLY_EXPECT_EQ_INT(kly_input_map_binding(m, jump, 0).code, def0.code);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(kly_editor_input_map(t.ed), jump), 2);
    KLY_EXPECT_EQ_INT(kly_input_map_binding(kly_editor_input_map(t.ed), jump, 1).code, KLY_KEY_J);
    /* through the panel: right click the header, Reset to defaults */
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Input Map", true));
    edt_frames(&t, 4);
    right_click(&t, "input.jump");
    edt_frames(&t, 3);
    KLY_EXPECT(edt_click(&t, "input.jump.reset", false));
    edt_frames(&t, 3);
    m = kly_editor_input_map(t.ed);
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(m, jump), 2);
    KLY_EXPECT_EQ_INT(kly_input_map_binding(m, jump, 0).code, def0.code);
    /* a new action resets to no bindings */
    uint32_t crouch = kly_editor_input_add_action(t.ed, "crouch", KLY_ACTION_BUTTON);
    KLY_EXPECT(crouch != KLY_ACTION_NONE);
    k.code = KLY_KEY_C;
    KLY_EXPECT(kly_editor_input_add_binding(t.ed, crouch, &k));
    KLY_EXPECT(kly_editor_input_reset_action(t.ed, crouch));
    KLY_EXPECT_EQ_INT(kly_input_map_binding_count(kly_editor_input_map(t.ed), crouch), 0);
    /* Remove action from the menu (the new action's header is the last:
     * scrolled into view first) */
    edt_frames(&t, 3);
    KLY_EXPECT(edt_scroll_to(&t, "input.crouch"));
    edt_frames(&t, 2);
    right_click(&t, "input.crouch");
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "input.crouch.remove_action", &(KlyEditorRect){ 0 }));
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "Remove component", &(KlyEditorRect){ 0 }));
    if (edt_click(&t, "input.crouch.remove_action", false)) {
        edt_frames(&t, 3);
        KLY_EXPECT(kly_input_map_find(kly_editor_input_map(t.ed), "crouch") == KLY_ACTION_NONE);
        KLY_EXPECT(kly_editor_undo(t.ed));
        KLY_EXPECT(kly_input_map_find(kly_editor_input_map(t.ed), "crouch") != KLY_ACTION_NONE);
    } else {
        KLY_EXPECT(!"the Remove action item");
    }
    edt_fini(&t);
}

/* Physics layers: names and ignored pairs in project.kproj, one undo step
 * each, read back on reopen. */
KLY_TEST(editor_settings_physics_layers) {
    EdT t;
    edt_init(&t, "settings_layers", 1280, 800, false);
    char root[600];
    new_project(&t, "Layers", root, sizeof root);
    KlyPhysicsLayers l;
    kly_editor_physics_layers(t.ed, &l);
    KLY_EXPECT_STR(l.names[KLY_LAYER_USER], "User6");
    snprintf(l.names[KLY_LAYER_USER], sizeof l.names[0], "Enemies");
    snprintf(l.names[KLY_LAYER_USER + 1], sizeof l.names[0], "Pickups");
    KLY_EXPECT(kly_editor_set_physics_layers(t.ed, &l));
    l.ignore[KLY_LAYER_USER] |= 1u << (KLY_LAYER_USER + 1);
    l.ignore[KLY_LAYER_USER + 1] |= 1u << KLY_LAYER_USER;
    KLY_EXPECT(kly_editor_set_physics_layers(t.ed, &l));
    KlyPhysicsLayers bad = l;
    snprintf(bad.names[KLY_LAYER_USER + 2], sizeof bad.names[0], "Enemies");
    KLY_EXPECT(!kly_editor_set_physics_layers(t.ed, &bad)); /* a repeated name */
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "project.kproj", "physics-layers"));
    KLY_EXPECT(file_has(root, "project.kproj", "\"Enemies\""));
    KLY_EXPECT(kly_editor_undo(t.ed));
    KlyPhysicsLayers u;
    kly_editor_physics_layers(t.ed, &u);
    KLY_EXPECT_EQ_INT(u.ignore[KLY_LAYER_USER], 0);
    KLY_EXPECT_STR(u.names[KLY_LAYER_USER], "Enemies");
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_save(t.ed));
    reopen(&t, root);
    kly_editor_physics_layers(t.ed, &u);
    KLY_EXPECT_STR(u.names[KLY_LAYER_USER + 1], "Pickups");
    KLY_EXPECT(((u.ignore[KLY_LAYER_USER] >> (KLY_LAYER_USER + 1)) & 1u) != 0);
    KLY_EXPECT_EQ_INT(kly_physics_layers_find(&u, "Enemies"), KLY_LAYER_USER);
    /* the panel's section draws with its anchors */
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Project Settings", true));
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "physics.layer.6", &(KlyEditorRect){ 0 }));
    edt_fini(&t);
}

/* ---- characters ---- */

KLY_TEST(editor_settings_character_asset_and_player_character) {
    EdT t;
    edt_init(&t, "settings_char", 1280, 800, false);
    char root[600];
    new_project(&t, "Look", root, sizeof root);
    kly_editor_assets_wait(t.ed);
    uint64_t guid = kly_editor_new_character(t.ed, "jac");
    KLY_REQUIRE(guid != 0);
    KLY_EXPECT_EQ_U64(kly_editor_character_asset(t.ed), guid);
    KLY_EXPECT(kly_editor_new_character(t.ed, "jac") == 0); /* exists */
    KLY_EXPECT(file_exists(root, "assets/characters/jac.kchar"));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(kly_editor_character_set_seed(t.ed, 4866371));
    KLY_EXPECT_EQ_INT(unsaved(&t), 1);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    KLY_EXPECT(kly_editor_redo(t.ed));
    KLY_EXPECT(kly_editor_set_player_character(t.ed, guid));
    KLY_EXPECT(!kly_editor_set_player_character(t.ed, 77));
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT(file_has(root, "assets/characters/jac.kchar", "seed=4866371"));
    char want[64];
    snprintf(want, sizeof want, "player character=%llu\n", (unsigned long long)guid);
    KLY_EXPECT(file_has(root, "project.kproj", want));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    reopen(&t, root);
    KLY_EXPECT_EQ_U64(kly_project_player_character(kly_editor_project(t.ed)), guid);
    KLY_EXPECT(kly_editor_character_open(t.ed, guid));
    KLY_EXPECT_EQ_U64(kly_editor_character_asset(t.ed), guid);
    edt_fini(&t);
}

/* ---- the walkthrough's files, made in the editor ---- */

KLY_TEST(editor_settings_recreate_jac_project_files) {
    EdT t;
    edt_init(&t, "settings_jac", 1280, 800, false);
    char root[600];
    new_project(&t, "jac", root, sizeof root);
    /* chapter 1: the grid, the title, the input map (New Project's default) */
    KlyEditorWorldDesc m = world_desc("Main", 1, kly_iv3(32, 16, 32), 4.0f, NULL);
    KLY_EXPECT(kly_editor_set_world(t.ed, "Main", &m));
    KLY_EXPECT(kly_editor_set_project_title(t.ed, "Jac's First Session"));
    KLY_EXPECT(kly_editor_set_project_version(t.ed, "0.1.0"));
    /* chapter 3: Outdoors with its environment */
    KlyEditorWorldDesc o = world_desc("Outdoors", 8, kly_iv3(64, 32, 64), 16.0f, "terrain");
    KLY_EXPECT(kly_editor_new_world(t.ed, &o));
    KlyEnvironmentDesc env = outdoors_env();
    KLY_EXPECT(kly_editor_set_environment(t.ed, "Outdoors", &env));
    /* chapter 5: Spirit, paired with Main */
    KlyEditorWorldDesc s = world_desc("Spirit", 3, kly_iv3(32, 16, 32), 4.0f, NULL);
    KLY_EXPECT(kly_editor_new_world(t.ed, &s));
    KLY_EXPECT(kly_editor_pair_worlds(t.ed, "Main", "Spirit", false));
    /* chapter 4's gameplay is scripts/: no module to list */
    KLY_EXPECT(kly_editor_save(t.ed));
    char *mine = read_text(root, "project.kproj"), *ex = example_text("project.kproj");
    KLY_EXPECT(mine && ex);
    if (mine && ex) KLY_EXPECT_STR(mine, ex);
    kly_free(mine);
    kly_free(ex);
    mine = read_text(root, "input.kdl");
    ex = example_text("input.kdl");
    if (mine && ex) KLY_EXPECT_STR(mine, ex);
    kly_free(mine);
    kly_free(ex);
    mine = read_text(root, "worlds/Spirit/Spirit.kworld");
    ex = example_text("worlds/Spirit/Spirit.kworld");
    char a[256], b[256];
    head(mine, 4, a, sizeof a);
    head(ex, 4, b, sizeof b);
    KLY_EXPECT_STR(a, b);
    kly_free(mine);
    kly_free(ex);
    edt_fini(&t);
}

/* ---- terrain settings and foliage types (the Outdoors chapter) ---- */

static KlyTerrainLayer jac_layer(const char *name, float r, float g, float b, float detail, KlyTerrainStyle style) {
    KlyTerrainLayer l = { .color = { r, g, b, 1.0f }, .detail = detail, .style = (uint32_t)style };
    snprintf(l.name, sizeof l.name, "%s", name);
    return l;
}

/* A type as the Foliage panel's Add type makes it, then its properties set. */
static KlyFoliageType jac_type(const char *name, KlyFoliageShape shape, uint32_t layer, float density, float max_slope,
                               float min_height, float size, float r, float g, float b, bool hlod) {
    KlyFoliageType f = { .layer = layer, .density = density, .max_slope_deg = max_slope, .min_height = min_height,
                         .max_height = 96.0f, .min_scale = 0.75f, .max_scale = 1.3f, .size = size, .shape = (uint32_t)shape,
                         .color = { r, g, b, 1.0f }, .hlod = hlod,
                         .clearance = shape == KLY_FOLIAGE_GRASS || shape == KLY_FOLIAGE_FLOWER || shape == KLY_FOLIAGE_REED ? 0.0f : 6.0f };
    snprintf(f.name, sizeof f.name, "%s", name);
    return f;
}

/* The walkthrough's "Add the terrain settings" through the editor: World
 * Settings' resolution and heights, the Terrain panel's layers and the
 * Foliage panel's types give the example's `terrain` node. */
KLY_TEST(editor_settings_recreate_jac_terrain_and_foliage) {
    EdT t;
    edt_init(&t, "settings_jac_terrain", 1280, 800, false);
    char root[600];
    new_project(&t, "jac", root, sizeof root);
    KlyEditorWorldDesc o = world_desc("Outdoors", 8, kly_iv3(64, 32, 64), 16.0f, "terrain");
    KLY_EXPECT(kly_editor_new_world(t.ed, &o));
    KLY_EXPECT(kly_editor_set_active_zone(t.ed, "Outdoors", kly_iv3(0, 0, 0)));
    KlyTerrainSettings s;
    KLY_REQUIRE(kly_editor_terrain_settings(t.ed, "Outdoors", &s));
    /* World Settings: 1 m samples over 64 m cells, -32 to 96 m */
    s.resolution = 65, s.height_min = -32, s.height_max = 96;
    /* Terrain panel: the four default layers renamed and recoloured, mud added */
    s.layers[0] = jac_layer("grass", 0.22f, 0.40f, 0.11f, 0.35f, KLY_TERRAIN_STYLE_GRASS);
    s.layers[1] = jac_layer("dirt", 0.40f, 0.30f, 0.18f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    s.layers[2] = jac_layer("rock", 0.45f, 0.44f, 0.42f, 0.50f, KLY_TERRAIN_STYLE_ROCK);
    s.layers[3] = jac_layer("meadow", 0.36f, 0.47f, 0.15f, 0.40f, KLY_TERRAIN_STYLE_GRASS);
    KLY_EXPECT(kly_editor_set_terrain_settings(t.ed, "Outdoors", &s));
    KlyTerrainLayer mud = jac_layer("mud", 0.33f, 0.2f, 0.09f, 0.30f, KLY_TERRAIN_STYLE_DIRT);
    KLY_EXPECT_EQ_INT(kly_editor_terrain_add_layer(t.ed, "Outdoors", &mud), 4);
    /* Foliage panel: the fifteen types */
    const float dry = -0.1f;
    KlyFoliageType f[15];
    f[0] = jac_type("tuft", KLY_FOLIAGE_GRASS, 0, 0.3f, 30, dry, 0.55f, 0.27f, 0.50f, 0.13f, false);
    f[1] = jac_type("flower", KLY_FOLIAGE_FLOWER, 3, 0.2f, 25, dry, 0.5f, 0.95f, 0.78f, 0.22f, false);
    f[2] = jac_type("bush", KLY_FOLIAGE_BUSH, 0, 0.002f, 25, dry, 1.3f, 0.20f, 0.40f, 0.13f, true);
    f[3] = jac_type("pine", KLY_FOLIAGE_PINE, 0, 0.0009f, 35, 5, 10.0f, 0.12f, 0.27f, 0.12f, true);
    f[3].min_scale = 0.5f, f[3].max_scale = 1.2f;
    f[4] = jac_type("boulder", KLY_FOLIAGE_ROCK, 2, 0.004f, 60, dry, 1.2f, 0.52f, 0.50f, 0.47f, true);
    f[5] = jac_type("oak", KLY_FOLIAGE_TREE, 0, 0.0007f, 25, 2, 8.5f, 0.22f, 0.42f, 0.12f, true);
    f[5].min_scale = 0.55f, f[5].max_scale = 1.25f;
    f[6] = jac_type("meadow grass", KLY_FOLIAGE_GRASS, 3, 0.4f, 25, dry, 0.45f, 0.36f, 0.54f, 0.14f, false);
    f[7] = jac_type("bluebell", KLY_FOLIAGE_FLOWER, 3, 0.08f, 25, dry, 0.4f, 0.45f, 0.48f, 0.95f, false);
    f[8] = jac_type("spruce", KLY_FOLIAGE_SPRUCE, 0, 0.0006f, 30, 8, 11.0f, 0.09f, 0.22f, 0.13f, true);
    f[8].min_scale = 0.5f, f[8].max_scale = 1.2f;
    f[9] = jac_type("kaykit stone", KLY_FOLIAGE_ROCK, 2, 0.002f, 60, dry, 6.0f, 1, 1, 1, true);
    f[9].mesh = 15045886345244223577ull; /* the model picked in the asset field */
    f[10] = jac_type("reed", KLY_FOLIAGE_REED, 4, 1.4f, 40, -0.5f, 1.2f, 0.36f, 0.43f, 0.15f, false);
    f[10].max_height = -0.04f, f[10].min_scale = 0.6f;
    f[11] = jac_type("marsh marigold", KLY_FOLIAGE_FLOWER, 4, 0.12f, 40, -0.2f, 0.4f, 0.98f, 0.8f, 0.12f, false);
    f[11].max_height = 0.02f;
    f[12] = jac_type("birch", KLY_FOLIAGE_BIRCH, 0, 0.00025f, 25, 1, 10.0f, 0.36f, 0.54f, 0.16f, true);
    f[12].min_scale = 0.6f, f[12].max_scale = 1.2f;
    f[13] = jac_type("hawthorn", KLY_FOLIAGE_ROUND_TREE, 0, 0.00025f, 25, 1, 5.0f, 0.25f, 0.44f, 0.12f, true);
    f[13].min_scale = 0.6f, f[13].max_scale = 1.2f;
    f[14] = jac_type("snag", KLY_FOLIAGE_DEAD_TREE, 0, 0.00008f, 30, 3, 7.0f, 0.4f, 0.36f, 0.3f, true);
    f[14].min_scale = 0.7f, f[14].max_scale = 1.1f;
    for (uint32_t i = 0; i < 15; ++i) KLY_EXPECT_EQ_INT(kly_editor_foliage_add_type(t.ed, "Outdoors", &f[i]), i);
    KLY_EXPECT(kly_editor_save(t.ed));
    KLY_EXPECT_EQ_INT(unsaved(&t), 0);
    char *text = read_text(root, "worlds/Outdoors/Outdoors.kworld"), *ex = example_text("worlds/Outdoors/Outdoors.kworld");
    char *ta = node_text(text, "terrain"), *tb = node_text(ex, "terrain");
    KLY_EXPECT(ta && tb);
    if (ta && tb) KLY_EXPECT_STR(ta, tb);
    kly_free(ta);
    kly_free(tb);
    kly_free(text);
    kly_free(ex);
    /* undo steps back through the types and layers to the defaults */
    for (int i = 0; i < 17; ++i) KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_terrain_settings(t.ed, "Outdoors", &s));
    KLY_EXPECT_EQ_INT(s.foliage_count, 0);
    KLY_EXPECT_EQ_INT(s.layer_count, 4);
    KLY_EXPECT_STR(s.layers[3].name, "sand");
    edt_fini(&t);
}

/* ---- the panels (screenshots) ---- */

KLY_TEST(editor_settings_panel_shots) {
    EdT t;
    edt_init(&t, "settings_shots", 1600, 1000, true);
    char root[600];
    new_project(&t, "jac", root, sizeof root);
    KlyEditorWorldDesc o = world_desc("Outdoors", 8, kly_iv3(64, 32, 64), 16.0f, "terrain");
    KLY_EXPECT(kly_editor_new_world(t.ed, &o));
    KlyEnvironmentDesc env = outdoors_env();
    KLY_EXPECT(kly_editor_set_environment(t.ed, "Outdoors", &env));
    KlyEditorWorldDesc s = world_desc("Spirit", 3, kly_iv3(128, 64, 128), 16.0f, NULL);
    KLY_EXPECT(kly_editor_new_world(t.ed, &s));
    KLY_EXPECT(kly_editor_pair_worlds(t.ed, "Main", "Spirit", false));
    KLY_EXPECT(kly_editor_add_module(t.ed, "jac_game"));
    KLY_EXPECT(kly_editor_set_active_zone(t.ed, "Outdoors", kly_iv3(0, 0, 0)));
    /* Project Settings with the New World form open */
    KLY_EXPECT(kly_editor_run_command(t.ed, "file.new_world"));
    edt_frames(&t, 6);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Create World", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Play from here", NULL));
    edt_shot(&t, "settings-project");
    KLY_EXPECT(kly_editor_show_panel(t.ed, "World Settings", true));
    edt_frames(&t, 6);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "cell.x", NULL));
    edt_shot(&t, "settings-world");
    /* the environment live in the viewport: a stroke makes the Meadow's ground */
    KlyTerrainBrush raise = { .tool = KLY_TERRAIN_RAISE, .falloff = KLY_FALLOFF_SMOOTH, .radius = 14, .strength = 3, .hardness = 0.3f };
    KlyVec2 pts[2] = { { 20, 40 }, { 44, 30 } };
    kly_editor_terrain_stroke(t.ed, &raise, pts, 2, NULL);
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Environment", true));
    edt_frames(&t, 2);
    KLY_EXPECT(edt_click(&t, "Show the sky in the viewport", false));
    edt_frames(&t, 6);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Use defaults", NULL));
    edt_shot(&t, "settings-environment");
    KLY_EXPECT(kly_editor_show_panel(t.ed, "Input Map", true));
    edt_frames(&t, 4);
    edt_shot(&t, "settings-input-map");
    kly_editor_assets_wait(t.ed);
    uint64_t guid = kly_editor_new_character(t.ed, "jac");
    KLY_EXPECT(guid != 0);
    /* the panel's front view once the bake lands */
    KlyEntity doc = kly_entity_by_guid(kly_editor_ecs(t.ed), kly_hash_combine(guid, 0x6b63686172ull));
    KLY_EXPECT(doc != 0);
    for (int i = 0; i < 600; i++) {
        bool pending = true;
        edt_frames(&t, 1);
        if (ed_char_view_bake(t.ed, doc, &pending, NULL, NULL) && !pending) break;
    }
    edt_frames(&t, 4);
    edt_shot(&t, "settings-character-asset");
    edt_fini(&t);
}

/* Project Settings: the start zone can be cleared (zone 0: (none) in its
 * combo); deleting a world from the panel asks first; Allow nudity adds
 * the player's nudity setting to the defaults at once; Add module makes
 * src/<name>/<name>.c when the module has no sources. */
KLY_TEST(editor_settings_start_none_world_confirm_nudity_module_starter) {
    EdT t;
    edt_init(&t, "settings_v1", 1280, 1400, false);
    char root[600];
    new_project(&t, "V1", root, sizeof root);
    KlyProject *p = kly_editor_project(t.ed);
    KlyWorld *w = kly_project_world(p, "Main");
    KlyIVec3 c = kly_iv3(1, 0, 0);
    KlyZoneKey gallery = 0;
    KLY_REQUIRE(kly_world_zone_create(w, &c, 1, "Gallery", &gallery));
    KLY_REQUIRE(kly_editor_set_start_zone(t.ed, gallery));
    KLY_EXPECT(kly_editor_set_start_zone(t.ed, 0));
    KLY_EXPECT_EQ_U64(kly_project_start_zone(p), 0);
    KLY_EXPECT(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_U64(kly_project_start_zone(p), gallery);
    /* nudity: the default settings get content.nudity as soon as it is allowed */
    KLY_EXPECT(kly_settings_find(kly_editor_default_settings(t.ed), "content.nudity") < 0);
    KLY_REQUIRE(kly_editor_set_project_content(t.ed, true, false));
    KLY_EXPECT(kly_settings_find(kly_editor_default_settings(t.ed), "content.nudity") >= 0);
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT(kly_settings_find(kly_editor_default_settings(t.ed), "content.nudity") < 0);
    /* deleting a world from the panel: the bin asks, Cancel keeps it, Delete world deletes */
    KlyEditorWorldDesc d = world_desc("Extra", 2, kly_iv3(64, 32, 64), 8.0f, NULL);
    KLY_REQUIRE(kly_editor_new_world(t.ed, &d));
    kly_editor_show_panel(t.ed, "Project Settings", true);
    edt_frames(&t, 4);
    KLY_REQUIRE(edt_scroll_to(&t, "world.Extra.delete"));
    KLY_REQUIRE(edt_click(&t, "world.Extra.delete", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_project_world(p, "Extra") != NULL);
    KLY_REQUIRE(edt_scroll_to(&t, "world.Extra.delete_cancel"));
    KLY_REQUIRE(edt_click(&t, "world.Extra.delete_cancel", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_project_world(p, "Extra") != NULL);
    KLY_EXPECT(!kly_editor_ui_find(t.ed, "world.Extra.delete_confirm", NULL));
    KLY_REQUIRE(edt_click(&t, "world.Extra.delete", false));
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_scroll_to(&t, "world.Extra.delete_confirm"));
    KLY_REQUIRE(edt_click(&t, "world.Extra.delete_confirm", false));
    edt_frames(&t, 3);
    KLY_EXPECT(kly_project_world(p, "Extra") == NULL);
    /* Add module: the folder and a starter source */
    KLY_REQUIRE(kly_editor_add_module(t.ed, "doors"));
    KLY_EXPECT(file_exists(root, "src/doors/doors.c"));
    KLY_EXPECT(file_has(root, "src/doors/doors.c", "KLY_MODULE_DECLARE()"));
    KLY_EXPECT(file_has(root, "src/doors/doors.c", "kly_module_load"));
    /* a module that has sources already gets none */
    char dir[800];
    snprintf(dir, sizeof dir, "%s/src", root);
    kly_fs_mkdirs(dir);
    snprintf(dir, sizeof dir, "%s/src/lamps.c", root);
    KLY_REQUIRE(kly_fs_write(dir, "/* mine */\n", 11));
    KLY_REQUIRE(kly_editor_add_module(t.ed, "lamps"));
    KLY_EXPECT(!file_exists(root, "src/lamps"));
    /* undo takes the module off the list, the file stays */
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_REQUIRE(kly_editor_undo(t.ed));
    KLY_EXPECT_EQ_INT(kly_project_module_count(p), 0);
    KLY_EXPECT(file_exists(root, "src/doors/doors.c"));
    edt_fini(&t);
}
