/* Editor extensions: the example extension (built by zig build into
 * <prefix>/extensions) loaded, used, hot-reloaded and refused in safe mode;
 * and the node graph editor driven through the UI. */
#include "test_editor_util.h"

#include "editor/ed_internal.h"
#include "kly/ecs.h"
#include "kly/editor_ext.h"
#include "kly/editor_undo.h"
#include "kly/graph.h"
#include "kly/reflect.h"

#if defined(_WIN32)
#define EXT_FILE "kly_ext_example.dll"
#elif defined(__APPLE__)
#define EXT_FILE "libkly_ext_example.dylib"
#else
#define EXT_FILE "libkly_ext_example.so"
#endif

/* Copies the built extension into the test dir; false (skip) if missing. */
static bool ext_copy(const EdT *t, char *out, size_t cap) {
    char exe[1024];
    if (!kly_editor_self_exe(exe, sizeof exe)) return false;
    KlyStr dir = kly_path_dirname(kly_str(exe));
    char src[1200];
    snprintf(src, sizeof src, "%.*s/../extensions/" EXT_FILE, KLY_STR_ARG(dir));
    size_t n;
    char *bytes = kly_fs_read(src, &n);
    if (!bytes) {
        fprintf(stderr, "    skip: %s not built\n", src);
        return false;
    }
    snprintf(out, cap, "%s/" EXT_FILE, t->dir);
    bool ok = kly_fs_write(out, bytes, n);
    kly_free(bytes);
    return ok;
}

static void drag(EdT *t, KlyEditorRect a, KlyEditorRect b) {
    KlyEvent e = { .type = KLY_EVENT_MOUSE_MOTION };
    e.motion.x = a.x + a.w / 2;
    e.motion.y = a.y + a.h / 2;
    kly_editor_feed(t->ed, &e);
    edt_frames(t, 1);
    KlyEvent d = { .type = KLY_EVENT_MOUSE_BUTTON_DOWN };
    d.button.button = KLY_MOUSE_LEFT;
    d.button.x = e.motion.x;
    d.button.y = e.motion.y;
    kly_editor_feed(t->ed, &d);
    edt_frames(t, 1);
    for (int i = 1; i <= 4; i++) {
        e.motion.x = a.x + a.w / 2 + (b.x + b.w / 2 - a.x - a.w / 2) * (float)i / 4;
        e.motion.y = a.y + a.h / 2 + (b.y + b.h / 2 - a.y - a.h / 2) * (float)i / 4;
        kly_editor_feed(t->ed, &e);
        edt_frames(t, 1);
    }
    d.type = KLY_EVENT_MOUSE_BUTTON_UP;
    d.button.x = e.motion.x;
    d.button.y = e.motion.y;
    kly_editor_feed(t->ed, &d);
    edt_frames(t, 2);
}

KLY_TEST(editor_ext_example_extension) {
    EdT t;
    edt_init(&t, "ext", 1280, 800, true);
    char lib[700];
    if (!ext_copy(&t, lib, sizeof lib)) {
        edt_fini(&t);
        return;
    }
    KLY_REQUIRE(kly_editor_new_project(t.ed, "Ext", t.dir, KLY_EDITOR_TEMPLATE_FIRST_PERSON));
    uint32_t id = kly_editor_ext_load_library(t.ed, lib);
    KLY_REQUIRE(id != 0);
    KLY_EXPECT_EQ_INT(kly_editor_ext_count(t.ed), 1);
    KLY_EXPECT(kly_editor_has_command(t.ed, "quest.new"));
    KLY_EXPECT(kly_editor_panel_open(t.ed, "Quest Browser"));
    KLY_EXPECT(kly_graph_type_find(kly_editor_graphs(t.ed), "quest") != NULL);
    /* Undoable extension command. */
    KLY_EXPECT(kly_editor_run_command(t.ed, "quest.bump"));
    KLY_EXPECT(kly_editor_undo(t.ed));
    /* Custom inspector (KlyTransform) and field widget (move_speed). */
    KlyEcs *ecs = kly_editor_ecs(t.ed);
    for (uint32_t i = 1; i < 256; i++) {
        KlyEntity e = kly_entity_from_index(ecs, i);
        if (e && kly_entity_name(ecs, e) && strcmp(kly_entity_name(ecs, e), "Player") == 0) kly_editor_select(t.ed, e);
    }
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Snap to ground", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Walk", NULL));
    /* Asset type: double-clicking its tile in the Assets panel opens a quest graph. */
    char quest[800];
    snprintf(quest, sizeof quest, "%s/assets/first.kquest", kly_editor_project_root(t.ed));
    KLY_REQUIRE(kly_fs_write(quest, "quest\n", 6));
    kly_editor_assets_wait(t.ed);
    kly_editor_show_panel(t.ed, "Assets", true);
    edt_frames(&t, 3);
    KLY_REQUIRE(edt_click(&t, "asset.first.kquest", true));
    edt_frames(&t, 5); /* press, release, press, release: one per frame */
    KLY_EXPECT(kly_editor_open_graph(t.ed) != NULL);
    if (t.px) edt_shot(&t, "assets_extension_type");
    KLY_EXPECT(kly_editor_open_asset(t.ed, "assets/first.kquest"));
    KLY_REQUIRE(kly_editor_open_graph(t.ed) != NULL);
    KlyGraph *g = kly_editor_open_graph(t.ed);
    KlyGraphId s = kly_graph_add_node(g, "quest.start", kly_v2(0, 0));
    KlyGraphId o = kly_graph_add_node(g, "quest.objective", kly_v2(260, 0));
    KlyGraphId e = kly_graph_add_node(g, "quest.end", kly_v2(520, 0));
    KLY_REQUIRE(s && o && e);
    edt_frames(&t, 4);
    /* End's required input is unconnected: a live error badge. */
    char badge[64];
    snprintf(badge, sizeof badge, "graph.badge.%u", e);
    KLY_EXPECT(kly_editor_ui_find(t.ed, badge, NULL));
    /* Connect Start -> Objective by dragging between the pins. */
    char a[64], b[64];
    snprintf(a, sizeof a, "graph.pin.%u.next", s);
    snprintf(b, sizeof b, "graph.pin.%u.prev", o);
    KlyEditorRect ra, rb;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, a, &ra) && kly_editor_ui_find(t.ed, b, &rb));
    drag(&t, ra, rb);
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 1);
    /* Node props in the Inspector, edited through the graph's own undo. */
    char node_anchor[64];
    snprintf(node_anchor, sizeof node_anchor, "graph.node.%u", o);
    KLY_REQUIRE(edt_click(&t, node_anchor, false));
    kly_editor_show_panel(t.ed, "Inspector", true);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "inspector.graph_node", NULL));
    KLY_REQUIRE(edt_click(&t, "text", false));
    edt_frames(&t, 1);
    kly_editor_ui_type(t.ed, "Find the key");
    edt_frames(&t, 2);
    edt_key(&t, KLY_KEY_RETURN, 0);
    edt_frames(&t, 3);
    KlyStrBuf saved = { 0 };
    kly_graph_save(g, &saved);
    KLY_EXPECT(strstr(kly_sb_cstr(&saved), "Find the key") != NULL);
    if (t.px) edt_shot(&t, "graph_node_inspector");
    KLY_EXPECT(kly_graph_undo(g)); /* the whole edit is one graph undo step */
    kly_sb_clear(&saved);
    kly_graph_save(g, &saved);
    KLY_EXPECT(strstr(kly_sb_cstr(&saved), "Find the key") == NULL);
    KLY_EXPECT(kly_graph_redo(g));
    kly_sb_clear(&saved);
    kly_graph_save(g, &saved);
    KLY_EXPECT(strstr(kly_sb_cstr(&saved), "Find the key") != NULL);
    kly_sb_free(&saved);
    /* Reroute: double-click the link to split it through a reroute node. */
    uint32_t nodes = kly_graph_node_count(g);
    char link_anchor[64];
    snprintf(link_anchor, sizeof link_anchor, "graph.link.%u", kly_graph_link_at(g, 0).id);
    edt_frames(&t, 2);
    KLY_REQUIRE(edt_click(&t, link_anchor, true));
    edt_frames(&t, 5);
    KLY_EXPECT_EQ_INT(kly_graph_node_count(g), nodes + 1);
    KLY_EXPECT_EQ_INT(kly_graph_link_count(g), 2);
    KLY_EXPECT(kly_editor_ui_find(t.ed, "graph.minimap", NULL));
    if (t.px) edt_shot(&t, "graph_editor");
    /* Graph undo through the editor's undo while the panel has focus. */
    KLY_EXPECT(kly_graph_can_undo(g));
    /* Hot reload: the library changed on disk. */
    size_t n;
    char *bytes = kly_fs_read(lib, &n);
    KLY_REQUIRE(bytes);
    kly_thread_sleep_ms(20);
    KLY_EXPECT(kly_fs_write(lib, bytes, n));
    kly_free(bytes);
    KLY_EXPECT_EQ_INT(kly_editor_ext_poll(t.ed), 1);
    KlyEditorExtInfo info = kly_editor_ext_info(t.ed, 0);
    KLY_EXPECT_EQ_INT(info.generation, 2);
    KLY_EXPECT(info.loaded);
    KLY_EXPECT(kly_editor_has_command(t.ed, "quest.new"));
    KLY_EXPECT(kly_editor_open_graph(t.ed) == NULL); /* graphs of a reloaded type are closed */
    edt_frames(&t, 2);
    KLY_EXPECT(kly_editor_ext_unload_library(t.ed, id));
    KLY_EXPECT(!kly_editor_has_command(t.ed, "quest.new"));
    KLY_EXPECT(kly_graph_type_find(kly_editor_graphs(t.ed), "quest") == NULL);
    edt_frames(&t, 2);
    edt_fini(&t);
}

KLY_TEST(editor_ext_safe_mode_loads_nothing) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "safe", 640, 480, false, &d);
    char lib[700];
    if (!ext_copy(&t, lib, sizeof lib)) return;
    const char *dirs[] = { t.dir };
    d.safe_mode = true;
    d.extension_dirs = dirs;
    d.extension_dir_count = 1;
    t.ed = kly_editor_create(&d);
    KLY_EXPECT_EQ_INT(kly_editor_ext_count(t.ed), 0);
    KLY_EXPECT_EQ_INT(kly_editor_ext_load_library(t.ed, lib), 0);
    kly_editor_destroy(t.ed);
    /* Without safe mode the directory scan loads it. */
    d.safe_mode = false;
    t.ed = kly_editor_create(&d);
    KLY_EXPECT_EQ_INT(kly_editor_ext_count(t.ed), 1);
    edt_fini(&t);
}

/* ---- the host's bookkeeping, with an extension compiled into the test ---- */

static int g_hook_calls, g_ext_panel_draws, g_ext_undo_freed;
static KlyTypeId g_ext_type;

static void st_ctor(void *ptr, uint32_t count, const KlyTypeDesc *type) {
    (void)type;
    g_hook_calls++;
    memset(ptr, 0, (size_t)count * sizeof(float));
}
static void st_panel(KlyEditorExtCtx *ctx, void *user) {
    (void)ctx, (void)user;
    g_ext_panel_draws++;
}
static bool st_cmd(KlyEditorExtCtx *ctx, void *user) {
    (void)ctx, (void)user;
    return true;
}
static void st_undo_free(void *d) {
    g_ext_undo_freed++;
    kly_free(d);
}
static void st_noop(void *d) { (void)d; }

static void st_load(KlyEditorExtCtx *ctx) {
    const KlyEditorApi *api = ctx->api;
    static const KlyFieldDesc fields[] = { { .name = "v", .type = KLY_TYPE_F32 } };
    static const KlyTypeDesc td = { .name = "ExtStaticValue", .kind = KLY_KIND_STRUCT, .size = sizeof(float),
                                    .align = _Alignof(float), .fields = fields, .field_count = 1,
                                    .hooks = { .ctor = st_ctor } };
    g_ext_type = api->register_type(ctx, &td);
    api->register_panel(ctx, "Console", NULL, st_panel, NULL);          /* replaces a built-in */
    api->register_command(ctx, "file.save", "Save (ext)", "File", 0, 0, st_cmd, NULL);
    api->register_panel(ctx, "Ext Static", NULL, st_panel, NULL);
}

static void st_push(KlyEditorExtCtx *ctx) {
    int *d = kly_alloc(sizeof(int));
    ctx->api->push_undo(ctx, &(KlyUndoCommandDesc){ .label = "Ext op", .redo = st_noop, .undo = st_noop,
                                                     .free = st_undo_free, .data = d });
}

static KlyEditorExtCtx *g_st_ctx;
static void st_load_keep(KlyEditorExtCtx *ctx) {
    st_load(ctx);
    g_st_ctx = ctx;
}

KLY_TEST(editor_ext_unload_restores_and_cleans) {
    EdT t;
    edt_init(&t, "ext_static", 640, 480, false);
    KLY_REQUIRE(kly_editor_new_project(t.ed, "ExtStatic", t.dir, KLY_EDITOR_TEMPLATE_EMPTY));
    KlyEditor *ed = t.ed;
    g_hook_calls = g_ext_panel_draws = g_ext_undo_freed = 0;
    uint32_t id = ed_ext_load_static(ed, "static", st_load_keep, NULL);
    KLY_REQUIRE(id != 0);
    /* Types are tagged with the extension that registered them. */
    KLY_REQUIRE(g_ext_type != 0);
    KLY_EXPECT_EQ_INT(kly_editor_ext_type_owner(ed, g_ext_type), id);
    KLY_EXPECT_EQ_INT(kly_editor_ext_type_owner(ed, KLY_TYPE_F32), 0);
    /* The built-in Console is replaced while the extension is loaded. */
    EdPanel *console = ed_find_panel(ed, "Console");
    KLY_REQUIRE(console);
    KLY_EXPECT_EQ_INT(console->owner, id);
    KLY_EXPECT(console->draw != ed_console_panel);
    /* An undo group is open when the extension goes away: its op leaves
     * the group, the field edit before it stays. */
    KlyEcs *ecs = kly_editor_ecs(ed);
    KlyEntity e = kly_entity_new(ecs);
    kly_entity_set_name(ecs, e, "Thing");
    kly_ensure(ecs, e, KlyTransform)->pos.x = 1;
    kly_undo_begin(ed->undo, "Mixed");
    KlyVec3 p = { 5, 0, 0 };
    KLY_EXPECT(kly_undo_set_field(ed->undo, e, KLY_ID(KlyTransform), "pos", &p));
    st_push(g_st_ctx);
    uint32_t depth = kly_undo_depth(ed->undo);
    KLY_EXPECT(kly_editor_ext_unload_library(ed, id));
    KLY_EXPECT_EQ_INT(g_ext_undo_freed, 1); /* freed while its code was still there */
    kly_undo_end(ed->undo);
    KLY_EXPECT_EQ_INT(kly_undo_depth(ed->undo), depth + 1);
    KLY_EXPECT(kly_undo_undo(ed->undo));
    KLY_EXPECT_NEAR(kly_get(ecs, e, KlyTransform)->pos.x, 1, 0);
    /* Built-ins are back; the extension's own panel is gone. */
    console = ed_find_panel(ed, "Console");
    KLY_REQUIRE(console);
    KLY_EXPECT_EQ_INT(console->owner, 0);
    KLY_EXPECT(console->draw == ed_console_panel);
    KLY_EXPECT(ed_find_panel(ed, "Ext Static") == NULL);
    KLY_EXPECT(kly_editor_has_command(ed, "file.save"));
    kly_vec_foreach(EdCommand, c, &ed->commands) if (strcmp(c->name, "file.save") == 0) KLY_EXPECT_EQ_INT(c->owner, 0);
    /* The type stays registered, orphaned: no owner, no hooks into the
     * extension's code. */
    KLY_EXPECT_EQ_INT(kly_editor_ext_type_owner(ed, g_ext_type), 0);
    const KlyTypeDesc *td = kly_types_get(ed->graph_types, g_ext_type);
    KLY_REQUIRE(td);
    KLY_EXPECT(td->hooks.ctor == NULL);
    edt_frames(&t, 2);
    KLY_EXPECT_EQ_INT(g_ext_panel_draws, 0);
    edt_fini(&t);
}

/* Two extensions replacing the same built-in, unloaded in load order: the
 * later one keeps it until it goes, then the built-in returns. */
static void st_load_b(KlyEditorExtCtx *ctx) { ctx->api->register_panel(ctx, "Console", NULL, st_panel, NULL); }

KLY_TEST(editor_ext_stacked_panel_replacements) {
    EdT t;
    edt_init(&t, "ext_stack", 640, 480, false);
    KlyEditor *ed = t.ed;
    uint32_t a = ed_ext_load_static(ed, "a", st_load, NULL);
    uint32_t b = ed_ext_load_static(ed, "b", st_load_b, NULL);
    KLY_REQUIRE(a && b);
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, b);
    KLY_EXPECT(kly_editor_ext_unload_library(ed, a));
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, b);
    KLY_EXPECT(kly_editor_ext_unload_library(ed, b));
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, 0);
    KLY_EXPECT(ed_find_panel(ed, "Console")->draw == ed_console_panel);
    edt_fini(&t);
}

/* The Extensions panel: an extension turned off unloads (its registrations
 * go), stays off at the next start (editor.kdl), and turns back on; Reload
 * loads it again as a new generation. */
KLY_TEST(editor_ext_enable_disable_and_reload) {
    EdT t;
    KlyEditorDesc d = { 0 };
    edt_init_desc(&t, "ext_toggle", 1280, 800, false, &d);
    t.ed = kly_editor_create(&d);
    KlyEditor *ed = t.ed;
    uint32_t id = ed_ext_load_static(ed, "stc", st_load_b, NULL);
    KLY_REQUIRE_OR_GOTO(id, done);
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, id);
    KLY_EXPECT(kly_editor_ext_enabled(ed, id));
    KLY_EXPECT_EQ_INT(kly_editor_ext_info(ed, 0).generation, 1);
    /* Reload: a new generation, the panel still replaced */
    KLY_REQUIRE_OR_GOTO(kly_editor_ext_reload(ed, id), done);
    KLY_EXPECT_EQ_INT(kly_editor_ext_info(ed, 0).generation, 2);
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, id);
    /* off: unloaded, listed, kept by name */
    KLY_REQUIRE_OR_GOTO(kly_editor_ext_set_enabled(ed, id, false), done);
    KLY_EXPECT(!kly_editor_ext_enabled(ed, id));
    KLY_EXPECT(!kly_editor_ext_info(ed, 0).loaded);
    KLY_EXPECT_EQ_INT(kly_editor_ext_count(ed), 1);
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, 0);
    KLY_EXPECT(!kly_editor_ext_reload(ed, id)); /* not while off */
    char cfg[700];
    snprintf(cfg, sizeof cfg, "%s/editor.kdl", d.config_dir);
    char *text = kly_fs_read(cfg, NULL);
    KLY_REQUIRE_OR_GOTO(text, done);
    KLY_EXPECT(strstr(text, "extensions-disabled \"stc\"") != NULL);
    kly_free(text);
    /* the panel: its check box turns it back on (panels draw with a project open) */
    KLY_REQUIRE_OR_GOTO(kly_editor_new_project(ed, "Ext", t.dir, KLY_EDITOR_TEMPLATE_EMPTY), done);
    kly_editor_show_panel(ed, "Extensions", true);
    edt_frames(&t, 4);
    KLY_EXPECT(kly_editor_ui_find(ed, "ext.stc.reload", NULL));
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "ext.stc.enabled", false), done);
    edt_frames(&t, 3);
    KLY_EXPECT(kly_editor_ext_enabled(ed, id));
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, id);
    KLY_REQUIRE_OR_GOTO(edt_click(&t, "ext.stc.enabled", false), done);
    edt_frames(&t, 3);
    KLY_EXPECT(!kly_editor_ext_enabled(ed, id));
    kly_editor_destroy(ed);
    /* the next start: listed, not loaded */
    t.ed = ed = kly_editor_create(&d);
    id = ed_ext_load_static(ed, "stc", st_load_b, NULL);
    KLY_REQUIRE_OR_GOTO(id, done);
    KLY_EXPECT(!kly_editor_ext_enabled(ed, id));
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, 0);
    KLY_REQUIRE_OR_GOTO(kly_editor_ext_set_enabled(ed, id, true), done);
    KLY_EXPECT_EQ_INT(ed_find_panel(ed, "Console")->owner, id);
done:
    edt_fini(&t);
}
