/* Editor extensions: the example extension (built by zig build into
 * <prefix>/extensions) loaded, used, hot-reloaded and refused in safe mode;
 * and the node graph editor driven through the UI. */
#include "test_editor_util.h"

#include "kly/ecs.h"
#include "kly/editor_ext.h"
#include "kly/graph.h"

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
